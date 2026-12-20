/*
 * did.c: the directory cache by parent directory and name
 *
 * Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief The directory cache: objects and absences by directory and name
 *
 * The directory cache, outside libafpclient's layers.
 * Lane: shared.
 * Northbound: the mid and low levels, the session layer, the open-fork list.
 * Southbound: the low level, the open-fork list's lock and the rings.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "codepage.h"
#include "did.h"
#include "lowlevel.h"
#include "resource.h"
#include "rings.h"

/* An object, or its absence, at a name in a listing's spelling; a name
 * beyond U+FFFF keeps each spelling, as its conversion copies it as is. */
struct dir_cache_entry {
    struct dir_cache_entry *next_name;
    struct dir_cache_entry *next_cnid;
    /*! The next entry on its parent's chain */
    struct dir_cache_entry *next_sibling;
    /*! What points at this entry on that chain, for an unlink in place */
    struct dir_cache_entry **pprev_sibling;
    /*! The parameters; cnid and isdir are the object's identity */
    struct afp_dirent e;
    /*! The identity holds until then, or the absence does */
    time_t did_expires;
    /*! The parameters hold until then, 0 when not held */
    time_t stat_expires;
    /*! The change a reply must postdate to store parameters: this object's,
     * or for a new entry the latest a dropped entry carried */
    uint64_t invalidated;
    /*! The number of the request whose reply the entry holds */
    uint64_t stored;
    /*! The serial of the latest listing that showed the object, 0 for none */
    uint64_t listed;
    unsigned int parent_did;
    uint32_t hash;
    uint16_t name_len;
    /*! An absence: no identity, no parameters */
    uint8_t negative;
    /*! Used since the clock hand passed */
    uint8_t referenced;
    /*! One attribute's value, for the kernel's second question */
    char *xattr_name;
    char *xattr_value;
    size_t xattr_len;
    time_t xattr_expires;
    char name[];
};

/*!
 * @brief Free an entry's attribute value
 *
 * @param[in,out] entry  the entry
 */
static void clear_xattr(struct dir_cache_entry *entry)
{
    free(entry->xattr_name);
    free(entry->xattr_value);
    entry->xattr_name = NULL;
    entry->xattr_value = NULL;
    entry->xattr_len = 0;
    entry->xattr_expires = 0;
}

/*!
 * @brief The lives' clock, which no step of the wall clock moves
 *
 * Linux's CLOCK_BOOTTIME counts a suspend; FreeBSD's stops in one.
 *
 * @returns CLOCK_BOOTTIME's seconds where defined, else CLOCK_MONOTONIC's
 */
static time_t clock_now(void)
{
    struct timespec ts;
#ifdef CLOCK_BOOTTIME

    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return ts.tv_sec;
    }

#endif
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

/*!
 * @brief The wall clock an object's age is measured on
 *
 * @returns time(2)
 */
static time_t wall_now(void)
{
    return time(NULL);
}

/*!
 * @brief Count a change, under the write lock, or number a request
 *
 * A request takes its number without the lock, so one count orders the
 * changes and the requests.
 *
 * @param[in,out] c  the cache
 * @returns the number
 */
static uint64_t count_change(struct dir_cache *c)
{
    return __atomic_add_fetch(&c->changes, 1, __ATOMIC_RELAXED);
}

/*!
 * @brief FNV-1a over the parent's ID and the name
 *
 * @param[in] parent_did  the directory's ID
 * @param[in] name        the name
 * @param[in] len         its length
 * @returns the hash
 */
static uint32_t hash_name(unsigned int parent_did, const char *name,
                          size_t len)
{
    uint32_t h = UINT32_C(2166136261);
    size_t i;

    for (i = 0; i < 4; i++) {
        h ^= (parent_did >> (8 * i)) & 0xffU;
        h *= UINT32_C(16777619);
    }

    for (i = 0; i < len; i++) {
        h ^= (unsigned char) name[i];
        h *= UINT32_C(16777619);
    }

    return h;
}

/*!
 * @brief Set up a volume's cache, empty
 *
 * @param[in,out] volume  the volume
 */
void dir_cache_init(struct afp_volume *volume)
{
    struct dir_cache *c = &volume->cache;
    memset(c, 0, sizeof(*c));
    c->max_entries = DIR_CACHE_MAX_ENTRIES;
    c->clock = clock_now;
    c->wall = wall_now;
    pthread_rwlock_init(&c->lock, NULL);
}

/*!
 * @brief Make the three tables at the first insert
 *
 * @param[in,out] c  the cache
 * @returns 0, or -ENOMEM
 */
static int make_tables(struct dir_cache *c)
{
    uint32_t n = 1;

    if (c->by_name) {
        return 0;
    }

    while (n < c->max_entries * 2U) {
        n <<= 1;
    }

    c->by_name = calloc(n, sizeof(*c->by_name));
    c->by_cnid = calloc(n, sizeof(*c->by_cnid));
    c->by_parent = calloc(n, sizeof(*c->by_parent));

    if (!c->by_name || !c->by_cnid || !c->by_parent) {
        free(c->by_name);
        free(c->by_cnid);
        free(c->by_parent);
        c->by_name = NULL;
        c->by_cnid = NULL;
        c->by_parent = NULL;
        return -ENOMEM;
    }

    c->buckets = n;
    return 0;
}

/*!
 * @brief Find a name's entry
 *
 * @param[in] c           the cache
 * @param[in] parent_did  the directory's ID
 * @param[in] name        the name
 * @param[in] len         its length
 * @param[in] hash        hash_name() of the two
 * @returns the entry, or NULL
 */
static struct dir_cache_entry *find_name(const struct dir_cache *c,
                                         unsigned int parent_did,
                                         const char *name, size_t len,
                                         uint32_t hash)
{
    if (c->by_name == NULL) {
        return NULL;
    }

    for (struct dir_cache_entry *p = c->by_name[hash & (c->buckets - 1)];
            p; p = p->next_name) {
        if (p->hash == hash && p->parent_did == parent_did
                && p->name_len == len && memcmp(p->name, name, len) == 0) {
            return p;
        }
    }

    return NULL;
}

/*!
 * @brief Find a name's entry by the name alone
 *
 * @param[in] c           the cache
 * @param[in] parent_did  the directory's ID
 * @param[in] name        the name
 * @returns the entry, or NULL
 */
static struct dir_cache_entry *find(const struct dir_cache *c,
                                    unsigned int parent_did, const char *name)
{
    size_t len = strlen(name);
    return find_name(c, parent_did, name, len,
                     hash_name(parent_did, name, len));
}

/*!
 * @brief Put an entry on its node ID's chain
 *
 * @param[in,out] c      the cache
 * @param[in,out] entry  the entry
 */
static void link_cnid(struct dir_cache *c, struct dir_cache_entry *entry)
{
    struct dir_cache_entry **head = &c->by_cnid[entry->e.cnid
                                                & (c->buckets - 1)];
    entry->next_cnid = *head;
    *head = entry;
}

/*!
 * @brief Take an entry off its node ID's chain; an absence is on none
 *
 * @param[in,out] c      the cache
 * @param[in,out] entry  the entry
 */
static void unlink_cnid(struct dir_cache *c, struct dir_cache_entry *entry)
{
    uint32_t slot = entry->e.cnid & (c->buckets - 1);

    if (entry->negative) {
        return;
    }

    for (struct dir_cache_entry **pp = &c->by_cnid[slot]; *pp;
            pp = &(*pp)->next_cnid) {
        if (*pp == entry) {
            *pp = entry->next_cnid;
            return;
        }
    }
}

/*!
 * @brief Take an entry out of the three tables and free it
 *
 * The entries made after it start from the change it carried.
 *
 * @param[in,out] c      the cache
 * @param[in]     entry  the entry
 */
static void drop(struct dir_cache *c, struct dir_cache_entry *entry)
{
    uint32_t slot = entry->hash & (c->buckets - 1);

    if (entry->invalidated > c->dropped_change) {
        c->dropped_change = entry->invalidated;
    }

    for (struct dir_cache_entry **pp = &c->by_name[slot]; *pp;
            pp = &(*pp)->next_name) {
        if (*pp == entry) {
            *pp = entry->next_name;
            break;
        }
    }

    unlink_cnid(c, entry);
    *entry->pprev_sibling = entry->next_sibling;

    if (entry->next_sibling) {
        entry->next_sibling->pprev_sibling = entry->pprev_sibling;
    }

    clear_xattr(entry);
    free(entry);
    c->count--;
}

/*!
 * @brief Evict one entry
 *
 * The clock hand clears the marks it passes and takes the first unmarked.
 *
 * @param[in,out] c  the cache
 */
static void evict_one(struct dir_cache *c)
{
    for (uint32_t steps = 0; steps < c->buckets * 2U; steps++) {
        struct dir_cache_entry **pp = &c->by_name[c->clock_hand];

        while (*pp) {
            if (__atomic_exchange_n(&(*pp)->referenced, 0,
                                    __ATOMIC_RELAXED)) {
                pp = &(*pp)->next_name;
                continue;
            }

            /* Moving on keeps this bucket's cleared marks for a full round. */
            drop(c, *pp);
            c->stats.evictions++;
            c->clock_hand = (c->clock_hand + 1U) & (c->buckets - 1);
            return;
        }

        c->clock_hand = (c->clock_hand + 1U) & (c->buckets - 1);
    }
}

/*!
 * @brief Make the entry for a name, evicting one when the cache is full
 *
 * It starts as an absence carrying the latest change a dropped entry had.
 *
 * @param[in,out] c           the cache
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name
 * @param[in]     len         its length
 * @param[in]     hash        hash_name() of the two
 * @returns the entry, or NULL without memory
 */
static struct dir_cache_entry *make(struct dir_cache *c,
                                    unsigned int parent_did,
                                    const char *name, size_t len,
                                    uint32_t hash)
{
    struct dir_cache_entry *entry;
    struct dir_cache_entry **head;

    if (make_tables(c)) {
        return NULL;
    }

    if (c->count >= c->max_entries) {
        evict_one(c);
    }

    entry = calloc(1, sizeof(*entry) + len + 1U);

    if (entry == NULL) {
        return NULL;
    }

    entry->parent_did = parent_did;
    entry->hash = hash;
    entry->name_len = (uint16_t) len;
    entry->negative = 1;
    entry->invalidated = c->dropped_change;
    memcpy(entry->name, name, len + 1U);
    head = &c->by_name[hash & (c->buckets - 1)];
    entry->next_name = *head;
    *head = entry;
    head = &c->by_parent[parent_did & (c->buckets - 1)];
    entry->next_sibling = *head;

    if (*head) {
        (*head)->pprev_sibling = &entry->next_sibling;
    }

    *head = entry;
    entry->pprev_sibling = head;
    c->count++;
    c->stats.inserts++;
    return entry;
}

/*!
 * @brief Find a name's entry, or make it
 *
 * @param[in,out] c           the cache
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name
 * @returns the entry, or NULL without memory
 */
static struct dir_cache_entry *find_or_make(struct dir_cache *c,
                                            unsigned int parent_did,
                                            const char *name)
{
    size_t len = strlen(name);
    uint32_t hash = hash_name(parent_did, name, len);
    struct dir_cache_entry *entry = find_name(c, parent_did, name, len,
                                              hash);
    return entry ? entry : make(c, parent_did, name, len, hash);
}

/*!
 * @brief Stamp a change on a name's entry, under the write lock
 *
 * A name the cache lacks, or holds as absent, gets an entry that answers for
 * nothing to carry the stamp; without memory it goes to dropped_change.
 *
 * @param[in,out] c           the cache
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name
 * @returns the entry, or NULL without memory
 */
static struct dir_cache_entry *stamp_name(struct dir_cache *c,
                                          unsigned int parent_did,
                                          const char *name)
{
    struct dir_cache_entry *entry = find_or_make(c, parent_did, name);

    if (entry) {
        if (entry->negative) {
            entry->did_expires = 0;
        }

        entry->invalidated = count_change(c);
        /* The stamp outlives the clock hand's next pass. */
        __atomic_store_n(&entry->referenced, 1, __ATOMIC_RELAXED);
        clear_xattr(entry);
    } else {
        c->dropped_change = count_change(c);
    }

    return entry;
}

/*!
 * @brief The life of an object's parameters
 *
 * @param[in] e     the record
 * @param[in] wall  the wall clock's time
 * @returns the life, in seconds
 */
static time_t stat_ttl(const struct afp_dirent *e, time_t wall)
{
    /* 64 bits: an old date's age overflows a 32-bit time_t */
    int64_t ttl = 0;

    if (e->valid & kFPModDateBit) {
        ttl = ((int64_t) wall - e->mod_ns / AFP_NS_PER_SEC) / 10;
    }

    if (ttl < DIR_CACHE_STAT_TTL_MIN) {
        return DIR_CACHE_STAT_TTL_MIN;
    }

    return ttl > DIR_CACHE_STAT_TTL_MAX ? DIR_CACHE_STAT_TTL_MAX : (time_t) ttl;
}

/*!
 * @brief Drop a directory's child folders, under the write lock
 *
 * The drop counts as a removal from the directory, so a reply sent before
 * it stores none of them again.
 *
 * @param[in,out] c    the cache
 * @param[in]     did  the directory's ID
 */
static void drop_child_folders(struct dir_cache *c, unsigned int did)
{
    struct dir_cache_entry *next;
    int dropped = 0;

    if (c->by_parent == NULL) {
        return;
    }

    for (struct dir_cache_entry *p = c->by_parent[did & (c->buckets - 1)];
            p; p = next) {
        next = p->next_sibling;

        if (p->parent_did == did && !p->negative && p->e.isdir
                && p->e.cnid != did) {
            drop(c, p);
            dropped = 1;
        }
    }

    if (dropped) {
        c->removals[did % DIR_CACHE_CNID_SLOTS] = count_change(c);
    }
}

/*!
 * @brief Store a record in its entry: an identity, with or without parameters
 *
 * The reply to a request numbered before the one whose reply the entry
 * holds stores nothing.
 *
 * @param[in,out] c          the cache
 * @param[in,out] entry      the entry
 * @param[in]     e          the record
 * @param[in]     sent       dir_cache_changes() before the request was sent
 * @param[in]     now        the cache's clock
 * @param[in]     wall       the wall clock's time
 * @param[in]     with_stat  whether the parameters hold
 */
static void store(struct dir_cache *c, struct dir_cache_entry *entry,
                  const struct afp_dirent *e, uint64_t sent, time_t now,
                  time_t wall, int with_stat)
{
    if (sent < entry->stored) {
        return;
    }

    /* An attribute's value is its object's alone. */
    if (entry->negative || entry->e.cnid != e->cnid) {
        clear_xattr(entry);
    }

    /* A folder dated later may hold a child folder another session
     * replaced: the walk asks the server for its child folders again. */
    if (!entry->negative && e->isdir && entry->e.cnid == e->cnid
            && (entry->e.valid & e->valid & kFPModDateBit)
            && e->mod_ns > entry->e.mod_ns) {
        drop_child_folders(c, e->cnid);
    }

    unlink_cnid(c, entry);
    entry->e = *e;
    entry->negative = 0;
    entry->stored = sent;
    entry->did_expires = now + DIR_CACHE_DID_TTL;
    entry->stat_expires = with_stat ? now + stat_ttl(e, wall) : 0;
    link_cnid(c, entry);
    __atomic_store_n(&entry->referenced, 1, __ATOMIC_RELAXED);
}

/*!
 * @brief Forget the parameters of every entry with a node ID, under the
 * write lock
 *
 * The slot stamps replies for the object's names the cache lacks yet.
 *
 * @param[in,out] c    the cache
 * @param[in]     did  the node ID
 */
static void invalidate_cnid(struct dir_cache *c, unsigned int did)
{
    c->cnid_changes[did % DIR_CACHE_CNID_SLOTS] = count_change(c);

    if (c->by_cnid == NULL) {
        return;
    }

    for (struct dir_cache_entry *p = c->by_cnid[did & (c->buckets - 1)];
            p; p = p->next_cnid) {
        if (p->e.cnid == did) {
            p->stat_expires = 0;
            p->invalidated = count_change(c);
            clear_xattr(p);
        }
    }
}

/*!
 * @brief Whether no change hit the reply's name or node ID after its request
 *
 * @param[in] c      the cache
 * @param[in] entry  the entry at the reply's name
 * @param[in] e      the reply's record
 * @param[in] sent   dir_cache_changes() before the request was sent
 * @returns 1 when they may, 0 otherwise
 */
static int params_hold(const struct dir_cache *c,
                       const struct dir_cache_entry *entry,
                       const struct afp_dirent *e, uint64_t sent)
{
    return entry->invalidated <= sent
           && c->cnid_changes[e->cnid % DIR_CACHE_CNID_SLOTS] <= sent;
}

/*!
 * @brief Whether a removal came after a request about a folder's object
 *
 * @param[in] c           the cache
 * @param[in] parent_did  the reply's folder
 * @param[in] cnid        the reply's object, or 0
 * @param[in] sent        dir_cache_changes() before the request was sent
 * @returns 1 when one did, or a purge
 */
static int removed_since(const struct dir_cache *c, unsigned int parent_did,
                         unsigned int cnid, uint64_t sent)
{
    return c->last_removal > sent
           || c->removals[parent_did % DIR_CACHE_CNID_SLOTS] > sent
           || (cnid != 0
               && c->cnid_removals[cnid % DIR_CACHE_CNID_SLOTS] > sent);
}

/*!
 * @brief Drop the objects a directory's entries hold, under the write lock
 *
 * @param[in,out] c       the cache
 * @param[in]     did     the directory's ID
 * @param[in]     serial  a listing's serial, whose entries stay with those
 *                        of the listings begun after it, or 0
 */
static void drop_children(struct dir_cache *c, unsigned int did,
                          uint64_t serial)
{
    struct dir_cache_entry *next;

    if (c->by_parent == NULL) {
        return;
    }

    for (struct dir_cache_entry *p = c->by_parent[did & (c->buckets - 1)];
            p; p = next) {
        next = p->next_sibling;

        /* A directory's own record is none of its objects. */
        if (p->parent_did == did && !p->negative && p->e.cnid != did
                && (serial == 0 || p->listed < serial)) {
            drop(c, p);
        }
    }
}

/*!
 * @brief A folder's record at its name, for its own ID and an empty name
 *
 * A folder has one record, its name's, which requests by its own ID share;
 * the root has no name's record.
 *
 * @param[in] c     the cache, under its lock
 * @param[in] did   the address's directory ID
 * @param[in] name  the address's name
 * @param[in] now   the cache's clock
 * @returns the latest such record whose identity holds, or NULL
 */
static struct dir_cache_entry *named_folder(const struct dir_cache *c,
                                            unsigned int did,
                                            const char *name, time_t now)
{
    struct dir_cache_entry *best = NULL;

    if (name[0] != '\0' || did == AFP_ROOT_DID || c->by_cnid == NULL) {
        return NULL;
    }

    for (struct dir_cache_entry *p = c->by_cnid[did & (c->buckets - 1)]; p;
            p = p->next_cnid) {
        if (!p->negative && p->e.cnid == did && p->e.isdir
                && p->name[0] != '\0' && now < p->did_expires
                && (!best || p->stored > best->stored)) {
            best = p;
        }
    }

    return best;
}

/*!
 * @brief Look a name up in its directory at a time of the cache's clock
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[out]    e           receives the record when its identity holds
 * @param[in]     now         the cache's clock
 * @param[in,out] tally       counts the lookup in place of the cache's
 *                            counters, or NULL
 * @returns dir_cache_lookup()'s answer
 */
static unsigned int lookup_at(struct afp_volume *volume,
                              unsigned int parent_did, const char *name,
                              struct afp_dirent *e, time_t now,
                              struct dir_cache_counts *tally)
{
    struct dir_cache *c = &volume->cache;
    struct dir_cache_counts *k = tally ? tally : &c->stats;
    size_t len = strlen(name);
    uint32_t hash = hash_name(parent_did, name, len);
    struct dir_cache_entry *entry;
    unsigned int found = 0;
    pthread_rwlock_rdlock(&c->lock);
    entry = named_folder(c, parent_did, name, now);
    entry = entry ? entry : find_name(c, parent_did, name, len, hash);

    if (entry && now < entry->did_expires) {
        /* Testing first keeps a hot entry's cache line shared by readers. */
        if (!__atomic_load_n(&entry->referenced, __ATOMIC_RELAXED)) {
            __atomic_store_n(&entry->referenced, 1, __ATOMIC_RELAXED);
        }

        if (entry->negative) {
            found = DIR_CACHE_NEGATIVE;
        } else {
            found = DIR_CACHE_DID;

            if (now < entry->stat_expires) {
                found |= DIR_CACHE_STAT;
            }

            *e = entry->e;
        }
    }

    pthread_rwlock_unlock(&c->lock);
    __atomic_add_fetch(found & DIR_CACHE_NEGATIVE ? &k->negative_hits
                       : found ? &k->hits : &k->misses, 1, __ATOMIC_RELAXED);

    if (found & DIR_CACHE_STAT) {
        __atomic_add_fetch(&k->stat_hits, 1, __ATOMIC_RELAXED);
    }

    return found;
}

/*!
 * @brief Look a name up in its directory
 *
 * @param[in]  volume      volume of the directory
 * @param[in]  parent_did  the directory's ID
 * @param[in]  name        the name, as dir_cache_resolve() gives it
 * @param[out] e           receives the record when its identity holds
 * @returns DIR_CACHE_DID when the object's identity holds, with
 *          DIR_CACHE_STAT when its parameters do too; DIR_CACHE_NEGATIVE
 *          for a name known to hold nothing; 0 for one the cache cannot
 *          answer for
 */
unsigned int dir_cache_lookup(struct afp_volume *volume,
                              unsigned int parent_did, const char *name,
                              struct afp_dirent *e)
{
    return lookup_at(volume, parent_did, name, e, volume->cache.clock(),
                     NULL);
}

/*!
 * @brief The node ID the cache's record of a name holds
 *
 * @param[in] volume      volume of the directory
 * @param[in] parent_did  the directory's ID
 * @param[in] name        the name, as dir_cache_resolve() gives it
 * @returns the node ID, or 0 where the cache holds no record of the name
 */
unsigned int dir_cache_node_id(struct afp_volume *volume,
                               unsigned int parent_did, const char *name)
{
    struct afp_dirent e;
    return (dir_cache_lookup(volume, parent_did, name, &e) & DIR_CACHE_DID)
           ? e.cnid : 0;
}

/*!
 * @brief Rank a record for dir_cache_find_node(): identity, then parameters
 *
 * @param[in] found  the record's dir_cache_find_node() answer
 * @returns 4, 3, 2 or 1
 */
static int node_rank(unsigned int found)
{
    return ((found & DIR_CACHE_DID) ? 3 : 1)
           + ((found & DIR_CACHE_STAT) ? 1 : 0);
}

/*!
 * @brief Find an object's record by its node ID
 *
 * Of several records (hard links), one whose identity holds wins, then one
 * whose parameters hold, then the latest stored, as choose_stamp() prefers.
 *
 * @param[in]  volume      the volume
 * @param[in]  cnid        the node ID
 * @param[out] parent_did  receives the record's directory
 * @param[out] name        receives its name, as dir_cache_resolve() gives it
 * @param[in]  size        bytes of name
 * @param[out] e           receives its parameters
 * @returns DIR_CACHE_DID or, for a lapsed identity, DIR_CACHE_LAPSED, either
 *          with DIR_CACHE_STAT where its parameters hold; 0 for no record
 */
unsigned int dir_cache_find_node(struct afp_volume *volume, unsigned int cnid,
                                 unsigned int *parent_did, char *name,
                                 size_t size, struct afp_dirent *e)
{
    struct dir_cache *c = &volume->cache;
    struct dir_cache_entry *best = NULL;
    unsigned int found = 0;
    time_t now = c->clock();
    pthread_rwlock_rdlock(&c->lock);

    for (struct dir_cache_entry *p = c->by_cnid
                                     ? c->by_cnid[cnid & (c->buckets - 1)]
                                     : NULL;
            p; p = p->next_cnid) {
        unsigned int kind;

        if (p->negative || p->e.cnid != cnid) {
            continue;
        }

        kind = (now >= p->did_expires ? DIR_CACHE_LAPSED : DIR_CACHE_DID)
               | (now < p->stat_expires ? DIR_CACHE_STAT : 0U);

        if (!best || node_rank(kind) > node_rank(found)
                || (node_rank(kind) == node_rank(found)
                    && p->stored > best->stored)) {
            best = p;
            found = kind;
        }
    }

    if (best) {
        if ((found & DIR_CACHE_DID)
                && !__atomic_load_n(&best->referenced, __ATOMIC_RELAXED)) {
            __atomic_store_n(&best->referenced, 1, __ATOMIC_RELAXED);
        }

        *parent_did = best->parent_did;
        snprintf(name, size, "%s", best->name);
        *e = best->e;
    }

    pthread_rwlock_unlock(&c->lock);
    return found;
}

/*!
 * @brief Look a name up as dir_cache_lookup() does, counting it in a tally
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[out]    e           receives the record when its identity holds
 * @param[in,out] tally       counts the lookup in place of the cache's
 *                            counters, or NULL
 * @returns dir_cache_lookup()'s answer
 */
unsigned int dir_cache_lookup_tallied(struct afp_volume *volume,
                                      unsigned int parent_did,
                                      const char *name, struct afp_dirent *e,
                                      struct dir_cache_counts *tally)
{
    return lookup_at(volume, parent_did, name, e, volume->cache.clock(),
                     tally);
}

/*!
 * @brief Add a tally of lookups to the cache's counters
 *
 * @param[in,out] volume  the volume
 * @param[in]     tally   the tallied lookups
 */
void dir_cache_add_tally(struct afp_volume *volume,
                         const struct dir_cache_counts *tally)
{
    struct dir_cache_counts *k = &volume->cache.stats;

    if (tally->hits) {
        __atomic_add_fetch(&k->hits, tally->hits, __ATOMIC_RELAXED);
    }

    if (tally->misses) {
        __atomic_add_fetch(&k->misses, tally->misses, __ATOMIC_RELAXED);
    }

    if (tally->negative_hits) {
        __atomic_add_fetch(&k->negative_hits, tally->negative_hits,
                           __ATOMIC_RELAXED);
    }

    if (tally->stat_hits) {
        __atomic_add_fetch(&k->stat_hits, tally->stat_hits, __ATOMIC_RELAXED);
    }
}

/*!
 * @brief Number a request ahead of its send
 *
 * The number is above every change counted and every request numbered
 * before it. The reply's store drops what a removal or a change counted
 * since may have outdated, and stores nothing over a later request's reply.
 *
 * @param[in] volume  the volume
 * @returns the number
 */
uint64_t dir_cache_changes(struct afp_volume *volume)
{
    return count_change(&volume->cache);
}

/*!
 * @brief Whether a record contradicts the entry at its name
 *
 * @param[in] entry  the entry
 * @param[in] e      the record
 * @returns 1 when the entry holds an absence, another object or another
 *          type, 0 otherwise
 */
static int contradicts(const struct dir_cache_entry *entry,
                       const struct afp_dirent *e)
{
    /* A reply gives a directory's type as 0x80, the cache's own record 1. */
    return entry->negative || entry->e.cnid != e->cnid
           || !entry->e.isdir != !e->isdir;
}

/*!
 * @brief A file record's date and length, which a window's stamp holds
 *
 * @param[in]  e       the record
 * @param[out] values  receives them
 * @returns 1 for a file's record with a node ID, a date and a data fork's
 *          length, 0 otherwise
 */
static int file_stamp(const struct afp_dirent *e, struct afp_stamp *values)
{
    if (e->isdir || e->cnid == 0
            || (e->valid & (kFPNodeIDBit | kFPModDateBit))
            != (kFPNodeIDBit | kFPModDateBit)
            || !(e->valid & (kFPExtDataForkLenBit | kFPDataForkLenBit))) {
        return 0;
    }

    values->mod_ns = e->mod_ns;
    values->size = e->size;
    return 1;
}

/*!
 * @brief Close the windows of a reply's file whose stamp differs from it
 *
 * Under the write lock, whether or not the store keeps the reply.
 *
 * @param[in]     volume  volume of the file
 * @param[in]     e       the reply's record
 * @param[in,out] closed  gains the windows closed
 */
static void close_differing(struct afp_volume *volume,
                            const struct afp_dirent *e, uint64_t *closed)
{
    struct afp_stamp values;

    if (file_stamp(e, &values)) {
        rings_close_file(volume->server, e->cnid, &values, 0, closed);
    }
}

/*!
 * @brief Store a reply's record at its name, under the write lock
 *
 * @param[in,out] c           the cache
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[in]     e           the record
 * @param[in]     sent        dir_cache_changes() before the request was sent
 * @param[in]     now         the cache's clock
 * @param[in]     wall        the wall clock's time
 * @param[in]     removed     removed_since()'s verdict on the reply
 */
static void upsert_locked(struct dir_cache *c, unsigned int parent_did,
                          const char *name, const struct afp_dirent *e,
                          uint64_t sent, time_t now, time_t wall, int removed)
{
    struct dir_cache_entry *entry = e->isdir
                                    ? named_folder(c, parent_did, name, now)
                                    : NULL;

    /* As at its name, its parent's removals count. The reply proves the
     * folder, not that its name holds it: the identity keeps its expiry. */
    if (entry) {
        time_t expires = entry->did_expires;

        if (!removed_since(c, entry->parent_did, e->cnid, sent)) {
            store(c, entry, e, sent, now, wall,
                  params_hold(c, entry, e, sent));
            entry->did_expires = expires;
        }

        return;
    }

    if (removed) {
        entry = find(c, parent_did, name);

        if (entry && contradicts(entry, e)) {
            drop(c, entry);
        }
    } else if ((entry = find_or_make(c, parent_did, name)) != NULL) {
        store(c, entry, e, sent, now, wall, params_hold(c, entry, e, sent));
    }
}

/*!
 * @brief Store a reply's record at its name
 *
 * A reply a removal overtook stores nothing and drops an entry it contradicts;
 * one a change overtook stores the identity alone.
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[in]     e           the record
 * @param[in]     sent        dir_cache_changes() before the request was sent
 */
void dir_cache_upsert(struct afp_volume *volume, unsigned int parent_did,
                      const char *name, const struct afp_dirent *e,
                      uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    time_t wall = c->wall();
    uint64_t closed[AFP_WINDOW_SET_WORDS] = { 0 };
    pthread_rwlock_wrlock(&c->lock);
    close_differing(volume, e, closed);
    upsert_locked(c, parent_did, name, e, sent, now, wall,
                  removed_since(c, parent_did, e->cnid, sent));
    pthread_rwlock_unlock(&c->lock);
    rings_queue_closed(volume->server, closed);
}

/*!
 * @brief Store FPGetForkParms' parameters in an open file's records by node ID
 *
 * The identity stays as it was, as the reply names no address; the file's
 * windows of another stamp close whether or not a record takes the reply.
 *
 * @param[in,out] volume  the volume
 * @param[in]     e       the reply's record, its node ID set
 * @param[in]     sent    dir_cache_changes() before the request was sent
 */
void dir_cache_fork_parameters(struct afp_volume *volume,
                               const struct afp_dirent *e, uint64_t sent)
{
    /* What a record keeps of its own: its folder, its resource fork's length */
    const uint32_t own_bits = kFPParentDirIDBit | kFPRsrcForkLenBit
                              | kFPExtRsrcForkLenBit;
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    time_t wall = c->wall();
    uint64_t closed[AFP_WINDOW_SET_WORDS] = { 0 };
    pthread_rwlock_wrlock(&c->lock);
    close_differing(volume, e, closed);

    for (struct dir_cache_entry *p = c->by_cnid
                                     ? c->by_cnid[e->cnid & (c->buckets - 1)]
                                     : NULL;
            p; p = p->next_cnid) {
        struct afp_dirent kept;

        if (p->negative || p->e.isdir || p->e.cnid != e->cnid
                || sent < p->stored || !params_hold(c, p, e, sent)) {
            continue;
        }

        kept = p->e;
        p->e = *e;
        p->e.parent_did = kept.parent_did;
        p->e.resourcesize = kept.resourcesize;
        p->e.valid = (e->valid & ~own_bits)
                     | (kept.valid & own_bits);
        p->stored = sent;
        p->stat_expires = now + stat_ttl(e, wall);
    }

    pthread_rwlock_unlock(&c->lock);
    rings_queue_closed(volume->server, closed);
}

/*!
 * @brief Remember that a name holds nothing, under the write lock
 *
 * @param[in,out] c           the cache
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[in]     sent        dir_cache_changes() before the request was sent
 * @param[in]     now         the cache's clock
 * @param[in]     removed     removed_since()'s verdict on the reply
 */
static void negative_locked(struct dir_cache *c, unsigned int parent_did,
                            const char *name, uint64_t sent, time_t now,
                            int removed)
{
    struct dir_cache_entry *entry;

    if (removed) {
        entry = find(c, parent_did, name);

        if (entry && !entry->negative) {
            drop(c, entry);
        }
    } else if ((entry = find_or_make(c, parent_did, name)) != NULL
               && entry->invalidated <= sent && entry->stored <= sent) {
        unlink_cnid(c, entry);
        memset(&entry->e, 0, sizeof(entry->e));
        entry->negative = 1;
        entry->stored = sent;
        entry->did_expires = now + DIR_CACHE_NEGATIVE_TTL;
        entry->stat_expires = 0;
        __atomic_store_n(&entry->referenced, 0, __ATOMIC_RELAXED);
        clear_xattr(entry);
    }
}

/*!
 * @brief Remember that a name holds nothing
 *
 * A removal or a change at the name since the request, or a later request's
 * reply, keeps it out, a removal dropping the name's object. Evicted first.
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[in]     sent        dir_cache_changes() before the request was sent
 */
void dir_cache_insert_negative(struct afp_volume *volume,
                               unsigned int parent_did, const char *name,
                               uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    pthread_rwlock_wrlock(&c->lock);
    negative_locked(c, parent_did, name, sent, now,
                    removed_since(c, parent_did, 0, sent));
    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Store a walk's answers under one write lock, every verdict first
 *
 * A folder's store can drop its child folders: a removal that must not keep
 * out the walk's answers there, nor let one in over a later reply's entry.
 *
 * @param[in,out] volume   volume of the walk
 * @param[in]     dids     the directory each name was asked in
 * @param[in]     names    the names, as dir_cache_resolve() gives them
 * @param[in]     entries  the answers' records
 * @param[in]     results  ll_fetch_entries()'s result for each: 0 stores a
 *                         record with a node ID, -ENOENT an absence
 * @param[in]     count    how many answers, AFP_LOOKUPS_TOGETHER at most
 * @param[in]     sent     dir_cache_changes() before the lookups were sent
 */
static void store_walked(struct afp_volume *volume, const unsigned int *dids,
                         const char *const *names,
                         const struct afp_dirent *entries, const int *results,
                         unsigned int count, uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    time_t wall = c->wall();
    int removed[AFP_LOOKUPS_TOGETHER];
    int later[AFP_LOOKUPS_TOGETHER];
    uint64_t closed[AFP_WINDOW_SET_WORDS] = { 0 };
    pthread_rwlock_wrlock(&c->lock);

    for (unsigned int i = 0; i < count; i++) {
        const struct dir_cache_entry *held = find(c, dids[i], names[i]);
        removed[i] = removed_since(c, dids[i],
                                   results[i] == 0 ? entries[i].cnid : 0,
                                   sent);
        later[i] = !removed[i] && held != NULL && held->stored > sent;
    }

    for (unsigned int i = 0; i < count; i++) {
        if (results[i] == 0) {
            close_differing(volume, &entries[i], closed);
        }

        if (later[i]) {
            continue;
        }

        if (results[i] == 0 && (entries[i].valid & kFPNodeIDBit)) {
            upsert_locked(c, dids[i], names[i], &entries[i], sent, now, wall,
                          removed[i]);
        } else if (results[i] == -ENOENT) {
            negative_locked(c, dids[i], names[i], sent, now, removed[i]);
        }
    }

    pthread_rwlock_unlock(&c->lock);
    rings_queue_closed(volume->server, closed);
}

/*!
 * @brief Store a directory's identity at its name, under the write lock
 *
 * An entry whose identity holds that ID keeps its parameters.
 *
 * @param[in,out] c           the cache
 * @param[in]     parent_did  its parent's ID
 * @param[in]     name        its name
 * @param[in]     did         its ID
 * @param[in]     sent        dir_cache_changes() before the request was sent
 * @param[in]     now         the cache's clock
 */
static void store_dir(struct dir_cache *c, unsigned int parent_did,
                      const char *name, unsigned int did, uint64_t sent,
                      time_t now)
{
    struct afp_dirent e;
    struct dir_cache_entry *entry = find_or_make(c, parent_did, name);
    memset(&e, 0, sizeof(e));
    e.cnid = did;
    e.isdir = 1;
    e.valid = kFPNodeIDBit;

    if (entry && (entry->negative || now >= entry->did_expires
                  || entry->e.cnid != did)) {
        store(c, entry, &e, sent, now, 0, 0);
    }
}

/*!
 * @brief Remember the ID a listing gives a directory
 *
 * A removal since the listing began keeps the ID out and drops an entry
 * holding another ID or an absence, as one of the two is stale.
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  its parent's ID
 * @param[in]     name        its name, as dir_cache_resolve() gives it
 * @param[in]     did         its ID
 * @param[in]     sent        dir_cache_changes() before the listing began
 */
void dir_cache_insert_dir(struct afp_volume *volume, unsigned int parent_did,
                          const char *name, unsigned int did, uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    struct dir_cache_entry *entry;
    pthread_rwlock_wrlock(&c->lock);

    if (!removed_since(c, parent_did, did, sent)) {
        store_dir(c, parent_did, name, did, sent, now);
    } else if ((entry = find(c, parent_did, name)) != NULL
               && (entry->negative || entry->e.cnid != did)) {
        drop(c, entry);
    }

    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Begin a listing
 *
 * @param[in,out] volume  volume of the directory
 * @returns the serial the listing's pages stamp their entries with, above
 *          every serial before it
 */
uint64_t dir_cache_listing(struct afp_volume *volume)
{
    struct dir_cache *c = &volume->cache;
    uint64_t serial;
    pthread_rwlock_wrlock(&c->lock);
    serial = ++c->listings;
    pthread_rwlock_unlock(&c->lock);
    return serial;
}

/*!
 * @brief Store a page of a listing, in one hold of the write lock
 *
 * A record changed since the page was sent keeps its identity alone; a page
 * a removal overtook only marks what it shows and drops what it contradicts.
 *
 * @param[in,out] volume  volume of the directory
 * @param[in]     l       the listing
 * @param[in]     first   the page's first entry in l
 * @param[in]     sent    dir_cache_changes() before the page's request
 * @param[in]     serial  dir_cache_listing()'s serial for the listing
 */
void dir_cache_insert_listing(struct afp_volume *volume,
                              const struct afp_listing *l, uint32_t first,
                              uint64_t sent, uint64_t serial)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    time_t wall = c->wall();
    struct afp_ring_key windows[AFP_RING_ENTRIES];
    uint64_t closed[AFP_WINDOW_SET_WORDS] = { 0 };
    unsigned int open;
    pthread_rwlock_wrlock(&c->lock);
    /* One copy closes the page's windows: no take runs under the lock. */
    open = rings_copy_windows(volume->server, windows);

    for (uint32_t i = first; i < l->count; i++) {
        const struct afp_dirent *e = &l->entries[i];
        const char *name = afp_dirent_name(l, e);
        struct dir_cache_entry *entry;
        struct afp_stamp values;
        int kept_out;

        if (e->kind != AFP_META_NONE || name[0] == '\0'
                || (e->valid & (kFPNodeIDBit | kFPParentDirIDBit))
                != (kFPNodeIDBit | kFPParentDirIDBit)) {
            continue;
        }

        if (open > 0 && file_stamp(e, &values)) {
            rings_close_copied(volume->server, windows, open, e->cnid,
                               &values, closed);
        }

        kept_out = removed_since(c, e->parent_did, e->cnid, sent);
        entry = kept_out || i >= c->max_entries / 2
                ? find(c, e->parent_did, name)
                : find_or_make(c, e->parent_did, name);

        if (entry == NULL) {
            continue;
        }

        /* A second object at the name, two spellings the conversion takes
         * as one, leaves an entry that answers for nothing. */
        if (entry->listed >= serial && contradicts(entry, e)) {
            unlink_cnid(c, entry);
            memset(&entry->e, 0, sizeof(entry->e));
            entry->negative = 1;
            entry->did_expires = 0;
            entry->stat_expires = 0;
            clear_xattr(entry);
            continue;
        }

        if (!kept_out) {
            store(c, entry, e, sent, now, wall,
                  params_hold(c, entry, e, sent));
        } else if (contradicts(entry, e)) {
            drop(c, entry);
            continue;
        }

        if (entry->listed < serial) {
            entry->listed = serial;
        }
    }

    pthread_rwlock_unlock(&c->lock);
    rings_queue_closed(volume->server, closed);
}

/*!
 * @brief Forget the objects a complete listing did not show
 *
 * The sweep counts as a removal from the directory: a reply about its
 * objects sent before may show one the listing did not.
 *
 * @param[in,out] volume  volume of the directory
 * @param[in]     did     the listed directory's ID
 * @param[in]     serial  the listing's serial
 */
void dir_cache_listed(struct afp_volume *volume, unsigned int did,
                      uint64_t serial)
{
    struct dir_cache *c = &volume->cache;
    pthread_rwlock_wrlock(&c->lock);
    drop_children(c, did, serial);
    c->removals[did % DIR_CACHE_CNID_SLOTS] = count_change(c);
    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Forget a directory a listing found empty, and its objects
 *
 * An empty listing carries no ID to check the cached one. The forget counts
 * as a removal from the folder and from its parent, as a reply about the
 * objects of either sent before may be stale.
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  its parent's ID
 * @param[in]     name        its name, as dir_cache_resolve() gives it
 * @returns 1 when the cache held the folder's identity, 0 when the folder's
 *          ID must come from the server for its objects to go
 */
int dir_cache_listed_empty(struct afp_volume *volume,
                           unsigned int parent_did, const char *name)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    struct dir_cache_entry *entry;
    uint64_t stamp;
    int found = 0;
    pthread_rwlock_wrlock(&c->lock);
    entry = find(c, parent_did, name);
    stamp = count_change(c);
    c->removals[parent_did % DIR_CACHE_CNID_SLOTS] = stamp;

    if (entry) {
        if (!entry->negative && now < entry->did_expires) {
            drop_children(c, entry->e.cnid, 0);
            c->removals[entry->e.cnid % DIR_CACHE_CNID_SLOTS] = stamp;
            found = 1;
        }

        drop(c, entry);
    }

    pthread_rwlock_unlock(&c->lock);
    return found;
}

/*!
 * @brief Whether a listing's record still holds: no change since its request
 *
 * The folder's own removals do not count: the listing's end moves them. A
 * slot another node shares costs the record its parameters alone.
 *
 * @param[in] volume  the volume
 * @param[in] did     the listed folder's ID
 * @param[in] name    the entry's name, as the listing holds it
 * @param[in] cnid    the object's node ID
 * @param[in] sent    the listing's dir_cache_changes()
 * @returns 1 when it holds, else 0
 */
int dir_cache_listed_holds(struct afp_volume *volume, unsigned int did,
                           const char *name, unsigned int cnid, uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    const struct dir_cache_entry *entry;
    int holds;
    pthread_rwlock_rdlock(&c->lock);
    entry = find(c, did, name);
    holds = c->last_removal <= sent
            && c->cnid_removals[cnid % DIR_CACHE_CNID_SLOTS] <= sent
            && c->cnid_changes[cnid % DIR_CACHE_CNID_SLOTS] <= sent
            && (entry ? entry->invalidated : c->dropped_change) <= sent;
    pthread_rwlock_unlock(&c->lock);
    return holds;
}

/*!
 * @brief Drop every entry of an object, under the write lock
 *
 * Each spelling of a name on a case-folding server is an entry of its own.
 *
 * @param[in,out] c     the cache
 * @param[in]     cnid  the object's node ID
 */
static void drop_object(struct dir_cache *c, unsigned int cnid)
{
    struct dir_cache_entry *next;

    if (c->by_cnid == NULL) {
        return;
    }

    for (struct dir_cache_entry *p = c->by_cnid[cnid & (c->buckets - 1)];
            p; p = next) {
        next = p->next_cnid;

        if (p->e.cnid == cnid) {
            drop(c, p);
        }
    }
}

/*!
 * @brief Forget a name and its object's entries, under the write lock
 *
 * The directory's parameters go, and the removal stamps the directory's
 * slot and the object's.
 *
 * @param[in,out] c           the cache
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name
 */
static void remove_name(struct dir_cache *c, unsigned int parent_did,
                        const char *name)
{
    struct dir_cache_entry *entry = find(c, parent_did, name);
    unsigned int cnid = entry && !entry->negative ? entry->e.cnid : 0;
    uint64_t stamp;

    if (entry) {
        drop(c, entry);
    }

    if (cnid) {
        drop_object(c, cnid);
    }

    invalidate_cnid(c, parent_did);
    stamp = count_change(c);
    c->removals[parent_did % DIR_CACHE_CNID_SLOTS] = stamp;

    if (cnid) {
        c->cnid_removals[cnid % DIR_CACHE_CNID_SLOTS] = stamp;
    }

    c->stats.invalidations++;
}

/*!
 * @brief Forget a name: its object is gone, or one is at it now
 *
 * Its directory's parameters go too, as its date and entry count changed.
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 */
void dir_cache_remove(struct afp_volume *volume, unsigned int parent_did,
                      const char *name)
{
    struct dir_cache *c = &volume->cache;
    pthread_rwlock_wrlock(&c->lock);
    remove_name(c, parent_did, name);
    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Remember the directory a create made at a name
 *
 * Forgets as dir_cache_remove() does, then keeps the ID unless a removal
 * counted since the create was sent may have moved the directory away.
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  its parent's ID
 * @param[in]     name        its name, as dir_cache_resolve() gives it
 * @param[in]     did         its ID, as the create's reply gives it
 * @param[in]     sent        dir_cache_changes() before the create was sent
 */
void dir_cache_made_dir(struct afp_volume *volume, unsigned int parent_did,
                        const char *name, unsigned int did, uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    int kept_out;
    pthread_rwlock_wrlock(&c->lock);
    kept_out = removed_since(c, parent_did, did, sent);
    remove_name(c, parent_did, name);

    if (!kept_out) {
        store_dir(c, parent_did, name, did, sent, now);
    }

    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Forget a directory's parameters: a request dated it
 *
 * @param[in,out] volume  volume of the directory
 * @param[in]     did     the directory's ID
 */
void dir_cache_forget_dir(struct afp_volume *volume, unsigned int did)
{
    struct dir_cache *c = &volume->cache;
    pthread_rwlock_wrlock(&c->lock);
    invalidate_cnid(c, did);
    c->stats.invalidations++;
    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Move an object's entry to its new directory and name
 *
 * The entries beneath a folder stay under its ID; its other names, the new
 * name's old entry and the parameters, both directories' too, go.
 *
 * @param[in,out] volume    volume of the directories
 * @param[in]     from_did  the old directory's ID
 * @param[in]     from      the old name, as dir_cache_resolve() gives it
 * @param[in]     to_did    the new directory's ID
 * @param[in]     to        the new name, as dir_cache_resolve() gives it
 * @param[in]     cnid      the object's node ID the cache held at the old
 *                          name before the request, or 0
 * @param[in]     sent      dir_cache_changes() before the move was sent
 */
void dir_cache_rename(struct afp_volume *volume, unsigned int from_did,
                      const char *from, unsigned int to_did, const char *to,
                      unsigned int cnid, uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    struct afp_dirent e;
    struct dir_cache_entry *entry;
    time_t expires = 0;
    memset(&e, 0, sizeof(e));
    pthread_rwlock_wrlock(&c->lock);
    entry = find(c, from_did, from);

    if (entry && cnid && !entry->negative && entry->e.cnid == cnid
            && now < entry->did_expires
            && !removed_since(c, from_did, cnid, sent)
            && !removed_since(c, to_did, 0, sent)) {
        e = entry->e;
        expires = entry->did_expires;
    }

    remove_name(c, from_did, from);

    if (cnid) {
        drop_object(c, cnid);
    }

    remove_name(c, to_did, to);

    if (expires && (entry = find_or_make(c, to_did, to)) != NULL) {
        e.parent_did = to_did;
        store(c, entry, &e, sent, now, 0, 0);
        entry->did_expires = expires;
    }

    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Carry a swap of two names into their entries
 *
 * Each entry takes the other's directory and name, as dir_cache_rename()
 * moves one; the objects' other names and both directories' parameters go.
 *
 * @param[in,out] volume  volume of the directories
 * @param[in]     dids    the two names' directories
 * @param[in]     names   the two names, as dir_cache_resolve() gives them
 * @param[in]     ids     the node IDs the cache held at them before the
 *                        request
 * @param[in]     sent    dir_cache_changes() before the request was sent
 */
void dir_cache_swap(struct afp_volume *volume, const unsigned int dids[2],
                    const char *const names[2], const unsigned int ids[2],
                    uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    time_t now = c->clock();
    struct afp_dirent e[2];
    time_t expires[2] = { 0, 0 };
    struct dir_cache_entry *entry;
    memset(e, 0, sizeof(e));
    pthread_rwlock_wrlock(&c->lock);

    for (int i = 0; i < 2; i++) {
        entry = find(c, dids[i], names[i]);

        if (entry && ids[i] && !entry->negative && entry->e.cnid == ids[i]
                && now < entry->did_expires
                && !removed_since(c, dids[i], ids[i], sent)
                && !removed_since(c, dids[1 - i], 0, sent)) {
            e[i] = entry->e;
            expires[i] = entry->did_expires;
        }
    }

    for (int i = 0; i < 2; i++) {
        remove_name(c, dids[i], names[i]);

        if (ids[i]) {
            drop_object(c, ids[i]);
        }
    }

    for (int i = 0; i < 2; i++) {
        if (expires[i] && (entry = find_or_make(c, dids[1 - i],
                                                names[1 - i])) != NULL) {
            e[i].parent_did = dids[1 - i];
            store(c, entry, &e[i], sent, now, 0, 0);
            entry->did_expires = expires[i];
        }
    }

    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Forget an object's parameters: a request changed them
 *
 * The node ID finds the object under a name another session gave it.
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[in]     cnid        the object's node ID, or 0 for the cache's
 */
void dir_cache_invalidate(struct afp_volume *volume, unsigned int parent_did,
                          const char *name, unsigned int cnid)
{
    struct dir_cache *c = &volume->cache;
    struct dir_cache_entry *entry;
    pthread_rwlock_wrlock(&c->lock);
    entry = stamp_name(c, parent_did, name);

    if (entry) {
        entry->stat_expires = 0;

        if (cnid == 0 && !entry->negative) {
            cnid = entry->e.cnid;
        }
    }

    /* A folder's own ID is its node ID, whose records hold it at its name. */
    if (cnid == 0 && name[0] == '\0') {
        cnid = parent_did;
    }

    if (cnid) {
        invalidate_cnid(c, cnid);
    }

    c->stats.invalidations++;
    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Check a file's record against what its open reported
 *
 * A record of another object goes, and one of another length forgets its
 * parameters, so a re-opened file another session replaced or grew reads
 * whole, as NFS's close-to-open consistency gives.
 *
 * @param[in,out] volume      volume of the file
 * @param[in]     parent_did  its directory's ID
 * @param[in]     name        its name, as dir_cache_resolve() gives it
 * @param[in]     cnid        the node ID the open reported, or 0
 * @param[in]     size        the data fork's length the open reported
 * @returns 1 when the record held another object or length, 0 otherwise
 */
int dir_cache_check_open(struct afp_volume *volume, unsigned int parent_did,
                         const char *name, unsigned int cnid, uint64_t size)
{
    struct dir_cache *c = &volume->cache;
    const struct dir_cache_entry *entry;
    int moved;
    int stale;
    pthread_rwlock_rdlock(&c->lock);
    entry = find(c, parent_did, name);
    moved = entry && !entry->negative && cnid != 0 && entry->e.cnid != cnid;
    stale = moved || (entry && !entry->negative && entry->stat_expires != 0
                      && entry->e.size != size);
    pthread_rwlock_unlock(&c->lock);

    if (moved) {
        dir_cache_remove(volume, parent_did, name);
    } else if (stale) {
        dir_cache_invalidate(volume, parent_did, name, 0);
    }

    return stale;
}

/*!
 * @brief Choose a window's stamp from the cache's records and the fork's own
 *
 * A record whose parameters hold gives it; else the fork's date, or a lapsed
 * record's, with the largest length known. The caller holds the cache's lock.
 *
 * @param[in]  c           the cache
 * @param[in]  cnid        the fork's node ID
 * @param[in]  fork_stamp  the fork's own stamp, or NULL
 * @param[in]  fork_size   the fork's recorded length
 * @param[out] stamp       receives the stamp
 * @returns 1 with a stamp, 0 where no record and no fork's stamp gives one
 */
static int choose_stamp(const struct dir_cache *c, unsigned int cnid,
                        const struct afp_stamp *fork_stamp,
                        uint64_t fork_size, struct afp_stamp *stamp)
{
    const struct dir_cache_entry *held = NULL;
    const struct dir_cache_entry *lapsed = NULL;
    const struct dir_cache_entry *p = c->by_cnid
                                      ? c->by_cnid[cnid & (c->buckets - 1)]
                                      : NULL;
    time_t now = c->clock();
    struct afp_stamp values;

    for (; p; p = p->next_cnid) {
        const struct dir_cache_entry **best = now < p->stat_expires
                                                  ? &held : &lapsed;

        if (p->e.cnid == cnid && file_stamp(&p->e, &values)
                && (!*best || p->stored > (*best)->stored)) {
            *best = p;
        }
    }

    if (held) {
        stamp->mod_ns = held->e.mod_ns;
        stamp->size = held->e.size;
        return 1;
    }

    if (!fork_stamp && !lapsed) {
        return 0;
    }

    stamp->mod_ns = fork_stamp ? fork_stamp->mod_ns : lapsed->e.mod_ns;
    stamp->size = fork_size;

    if (fork_stamp && fork_stamp->size > stamp->size) {
        stamp->size = fork_stamp->size;
    }

    if (lapsed && lapsed->e.size > stamp->size) {
        stamp->size = lapsed->e.size;
    }

    return 1;
}

/*!
 * @brief Open a window for a fork's read where the policy's rule allows it
 *
 * One hold of the cache's lock and the open-fork list's: no store, swap
 * or open for writing passes the opening by.
 *
 * @param[in]  volume      volume of the fork
 * @param[in]  fp          the fork, whose read-ahead lock the caller holds
 * @param[in]  fork_stamp  the fork's own stamp, or NULL
 * @param[in]  fork_size   the fork's recorded length
 * @param[in]  rule        the policy's rule
 * @param[in]  read        the rule's view of the read
 * @param[out] stamp       receives the window's stamp
 * @returns the window taken, open, or NULL where none opens
 */
struct afp_window *dir_cache_open_window(struct afp_volume *volume,
                                         struct afp_file_info *fp,
                                         const struct afp_stamp *fork_stamp,
                                         uint64_t fork_size,
                                         dir_cache_window_rule rule,
                                         const void *read,
                                         struct afp_stamp *stamp)
{
    struct dir_cache *c = &volume->cache;
    struct afp_window *w = NULL;
    unsigned int cnid;
    pthread_rwlock_rdlock(&c->lock);
    pthread_mutex_lock(&volume->open_forks_mutex);
    cnid = __atomic_load_n(&fp->cnid, __ATOMIC_RELAXED);

    if (choose_stamp(c, cnid, fork_stamp, fork_size, stamp)
            && rule(cnid, __atomic_load_n(&fp->writer_gate, __ATOMIC_ACQUIRE),
                    stamp, read)) {
        w = rings_window_take(volume->server, cnid, stamp,
                              __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED),
                              __atomic_load_n(&fp->session, __ATOMIC_RELAXED));
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    pthread_rwlock_unlock(&c->lock);
    return w;
}

/*!
 * @brief Forget an object's attribute value after a set or a removal
 *
 * The parameters stay, as no attribute is one of them; the stamp keeps out
 * a value read before, under every name of the object.
 *
 * @param[in,out] volume      volume of the object
 * @param[in]     parent_did  its directory's ID
 * @param[in]     name        its name, as dir_cache_resolve() gives it
 */
void dir_cache_forget_xattr(struct afp_volume *volume,
                            unsigned int parent_did, const char *name)
{
    struct dir_cache *c = &volume->cache;
    const struct dir_cache_entry *entry;
    unsigned int cnid;
    pthread_rwlock_wrlock(&c->lock);
    entry = stamp_name(c, parent_did, name);
    /* A folder by its own ID and an empty name is its node ID. */
    cnid = entry && !entry->negative ? entry->e.cnid
           : name[0] == '\0' ? parent_did : 0;

    if (cnid != 0) {
        c->cnid_changes[cnid % DIR_CACHE_CNID_SLOTS] = count_change(c);

        for (struct dir_cache_entry *p = c->by_cnid
                                         ? c->by_cnid[cnid & (c->buckets - 1)]
                                         : NULL;
                p; p = p->next_cnid) {
            if (p->e.cnid == cnid) {
                p->invalidated = count_change(c);
                clear_xattr(p);
            }
        }
    }

    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Read an attribute's value from its object's entry
 *
 * The value goes once read, as it serves the kernel's second question.
 *
 * @param[in,out] volume      volume of the object
 * @param[in]     parent_did  its directory's ID
 * @param[in]     name        its name, as dir_cache_resolve() gives it
 * @param[in]     xattr       the attribute's AFP name
 * @param[out]    value       receives the value, or NULL
 * @param[in]     size        capacity of value; 0 asks for the length alone
 * @returns the value's length, -ERANGE when value is too small, or -1
 *          when the entry holds no fresh value of that attribute
 */
int dir_cache_get_xattr(struct afp_volume *volume, unsigned int parent_did,
                        const char *name, const char *xattr, void *value,
                        size_t size)
{
    struct dir_cache *c = &volume->cache;
    struct dir_cache_entry *entry;
    int ret = -1;
    pthread_rwlock_wrlock(&c->lock);
    /* A folder by its own ID keeps its value on its name's record. */
    entry = named_folder(c, parent_did, name, c->clock());
    entry = entry ? entry : find(c, parent_did, name);

    if (entry && !entry->negative && entry->xattr_name
            && strcmp(entry->xattr_name, xattr) == 0
            && c->clock() < entry->xattr_expires) {
        if (size == 0) {
            ret = (int) entry->xattr_len;
        } else if (size < entry->xattr_len) {
            ret = -ERANGE;
        } else {
            memcpy(value, entry->xattr_value, entry->xattr_len);
            ret = (int) entry->xattr_len;
            clear_xattr(entry);
        }
    }

    pthread_rwlock_unlock(&c->lock);
    return ret;
}

/*!
 * @brief Keep an attribute's value on its object's entry
 *
 * Nothing is kept for an object the cache lacks, or for a reply a removal
 * or a change of the object overtook.
 *
 * @param[in,out] volume      volume of the object
 * @param[in]     parent_did  its directory's ID
 * @param[in]     name        its name, as dir_cache_resolve() gives it
 * @param[in]     xattr       the attribute's AFP name
 * @param[in]     value       the value
 * @param[in]     len         bytes of value
 * @param[in]     sent        dir_cache_changes() before the request was sent
 */
void dir_cache_set_xattr(struct afp_volume *volume, unsigned int parent_did,
                         const char *name, const char *xattr,
                         const void *value, size_t len, uint64_t sent)
{
    struct dir_cache *c = &volume->cache;
    struct dir_cache_entry *entry;
    char *copy_name;
    char *copy_value;
    pthread_rwlock_wrlock(&c->lock);
    entry = named_folder(c, parent_did, name, c->clock());
    entry = entry ? entry : find(c, parent_did, name);

    if (entry && !entry->negative
            && !removed_since(c, parent_did, entry->e.cnid, sent)
            && params_hold(c, entry, &entry->e, sent)) {
        copy_name = strdup(xattr);
        copy_value = malloc(len ? len : 1U);

        if (copy_name && copy_value) {
            clear_xattr(entry);
            memcpy(copy_value, value, len);
            entry->xattr_name = copy_name;
            entry->xattr_value = copy_value;
            entry->xattr_len = len;
            entry->xattr_expires = c->clock() + DIR_CACHE_XATTR_TTL;
        } else {
            free(copy_name);
            free(copy_value);
        }
    }

    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Read the cache's counters
 *
 * @param[in]  volume  the volume
 * @param[out] counts  receives the counters
 * @returns the entries held
 */
uint32_t dir_cache_counts(struct afp_volume *volume,
                          struct dir_cache_counts *counts)
{
    struct dir_cache *c = &volume->cache;
    uint32_t count;
    pthread_rwlock_rdlock(&c->lock);
    count = c->count;
    counts->hits = __atomic_load_n(&c->stats.hits, __ATOMIC_RELAXED);
    counts->misses = __atomic_load_n(&c->stats.misses, __ATOMIC_RELAXED);
    counts->stat_hits = __atomic_load_n(&c->stats.stat_hits,
                                        __ATOMIC_RELAXED);
    counts->negative_hits = __atomic_load_n(&c->stats.negative_hits,
                                            __ATOMIC_RELAXED);
    counts->fetches = __atomic_load_n(&c->stats.fetches, __ATOMIC_RELAXED);
    counts->inserts = c->stats.inserts;
    counts->evictions = c->stats.evictions;
    counts->invalidations = c->stats.invalidations;
    pthread_rwlock_unlock(&c->lock);
    return count;
}

/*!
 * @brief Forget every entry
 *
 * @param[in,out] volume  the volume
 */
void dir_cache_purge(struct afp_volume *volume)
{
    struct dir_cache *c = &volume->cache;
    pthread_rwlock_wrlock(&c->lock);

    for (uint32_t i = 0; c->by_name && i < c->buckets; i++) {
        while (c->by_name[i]) {
            drop(c, c->by_name[i]);
        }
    }

    c->last_removal = count_change(c);
    pthread_rwlock_unlock(&c->lock);
}

/*!
 * @brief Free a volume's cache
 *
 * @param[in,out] volume  the volume
 */
void dir_cache_destroy(struct afp_volume *volume)
{
    struct dir_cache *c = &volume->cache;
    dir_cache_purge(volume);
    free(c->by_name);
    free(c->by_cnid);
    free(c->by_parent);
    c->by_name = NULL;
    c->by_cnid = NULL;
    c->by_parent = NULL;
    pthread_rwlock_destroy(&c->lock);
}

/*!
 * @brief Store a read of a name's record: the record, or the name's absence
 *
 * A reply without a node ID holds no identity and is not stored.
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[in]     e           the record, where ret is 0
 * @param[in]     sent        dir_cache_changes() before the read was sent
 * @param[in]     ret         the read's answer: 0, -ENOENT for no object at
 *                            the name, or another negative errno
 * @returns ret
 */
int dir_cache_fetched(struct afp_volume *volume, unsigned int parent_did,
                      const char *name, const struct afp_dirent *e,
                      uint64_t sent, int ret)
{
    __atomic_add_fetch(&volume->cache.stats.fetches, 1, __ATOMIC_RELAXED);

    if (ret == 0 && (e->valid & kFPNodeIDBit)) {
        dir_cache_upsert(volume, parent_did, name, e, sent);
    } else if (ret == -ENOENT) {
        dir_cache_insert_negative(volume, parent_did, name, sent);
    }

    return ret;
}

/*!
 * @brief Read an object's record from the server and store it
 *
 * @param[in,out] volume      volume of the directory
 * @param[in]     parent_did  the directory's ID
 * @param[in]     name        the name, as dir_cache_resolve() gives it
 * @param[out]    e           receives the record
 * @returns ll_fetch_entries()'s result for the name, or its error
 */
int dir_cache_fetch(struct afp_volume *volume, unsigned int parent_did,
                    const char *name, struct afp_dirent *e)
{
    uint64_t sent = dir_cache_changes(volume);
    int result;
    int asked = ll_fetch_entries(volume, &parent_did, &name, 1, e, &result);
    return dir_cache_fetched(volume, parent_did, name, e, sent,
                             asked < 0 ? asked : result);
}

/*!
 * @brief Read a path's next component in the spelling the cache keeps
 *
 * @param[in]     volume     volume of the path
 * @param[in,out] p          the rest of the path, moved past the component
 * @param[out]    component  receives the component, AFPC_MAX_NAME_BYTES
 *                           long
 * @returns 1 for a component a slash follows, 0 for the last one, or a
 *          negative errno: -ENAMETOOLONG for one the record does not hold
 *          or a name not in ASCII the volume refuses, -EINVAL for one the
 *          volume's encoding does not hold, or -ENOMEM
 */
static int next_component(const struct afp_volume *volume, const char **p,
                          char *component)
{
    char wire[AFPC_MAX_NAME_BYTES];
    const char *s = *p + strspn(*p, "/");
    const char *slash = strchr(s, '/');
    size_t len = slash ? (size_t)(slash - s) : strlen(s);
    int ret;

    if (len >= AFPC_MAX_NAME_BYTES) {
        return -ENAMETOOLONG;
    }

    memcpy(component, s, len);
    component[len] = '\0';
    *p = s + len;

    if (!utf8_is_ascii(component, len)) {
        ret = ll_listed_name(volume, component, wire);

        if (ret) {
            return ret;
        }
    }

    return slash != NULL;
}

/*!
 * @brief Give the folder the cache last held at a name, whatever its age
 *
 * @param[in]  volume      volume of the directory
 * @param[in]  parent_did  the directory's ID
 * @param[in]  name        the name, as dir_cache_resolve() gives it
 * @param[in]  now         the cache's clock
 * @param[out] answered    receives 1 when the cache answers for the name,
 *                         with an identity or an absence that holds
 * @returns the folder's ID, or 0 for a name without a folder's record
 */
static unsigned int last_seen_folder(struct afp_volume *volume,
                                     unsigned int parent_did,
                                     const char *name, time_t now,
                                     int *answered)
{
    struct dir_cache *c = &volume->cache;
    const struct dir_cache_entry *entry;
    unsigned int id = 0;
    pthread_rwlock_rdlock(&c->lock);
    entry = find(c, parent_did, name);
    *answered = entry != NULL && now < entry->did_expires;

    if (entry != NULL && !entry->negative && entry->e.isdir) {
        id = entry->e.cnid;
    }

    pthread_rwlock_unlock(&c->lock);
    return id;
}

/*!
 * @brief Look up a path's next folders together, in the IDs the cache last held
 *
 * The batch stops at a component the cache answers for, unless fresh, and
 * before the path's last, which is the caller's.
 *
 * @param[in,out] volume  volume of the path
 * @param[in,out] did     the directory name is in; on success, the one the
 *                        last folder taken is in
 * @param[in]     name    the first folder, in the spelling the cache keeps
 * @param[in,out] p       the rest of the path after name; on success, the
 *                        rest after the last folder taken
 * @param[out]    e       receives the last folder's record
 * @param[in]     fresh   1 when the walk reads every component from the server
 * @returns 0, or a negative errno: ll_fetch_entries()'s, -ENOENT stored as an
 *          absence, -ENOTDIR for a file, or -EIO for a reply without a node ID
 */
static int fetch_directories(struct afp_volume *volume, unsigned int *did,
                             const char *name, const char **p,
                             struct afp_dirent *e, int fresh)
{
    struct afp_dirent entries[AFP_LOOKUPS_TOGETHER];
    unsigned int dids[AFP_LOOKUPS_TOGETHER];
    const char *names[AFP_LOOKUPS_TOGETHER];
    const char *rests[AFP_LOOKUPS_TOGETHER];
    int results[AFP_LOOKUPS_TOGETHER];
    char later[AFP_LOOKUPS_TOGETHER - 1][AFPC_MAX_NAME_BYTES];
    time_t now = volume->cache.clock();
    unsigned int count = 1;
    unsigned int checked;
    unsigned int id;
    int answered;
    uint64_t sent;
    int ret = 0;
    int n;
    dids[0] = *did;
    names[0] = name;
    rests[0] = *p;
    id = last_seen_folder(volume, *did, name, now, &answered);

    while (id != 0 && count < AFP_LOOKUPS_TOGETHER) {
        const char *next = rests[count - 1];

        if (next_component(volume, &next, later[count - 1]) != 1
                || next[strspn(next, "/")] == '\0') {
            break;
        }

        dids[count] = id;
        id = last_seen_folder(volume, id, later[count - 1], now, &answered);

        if (answered && !fresh) {
            break;
        }

        names[count] = later[count - 1];
        rests[count++] = next;
    }

    sent = dir_cache_changes(volume);
    n = ll_fetch_entries(volume, dids, names, count, entries, results);

    if (n < 0) {
        return n;
    }

    count = (unsigned int) n;
    __atomic_add_fetch(&volume->cache.stats.fetches, count, __ATOMIC_RELAXED);

    for (checked = 0; checked < count && ret == 0; checked++) {
        /* Asked in an ID the folder before it does not have. */
        if (checked > 0 && entries[checked - 1].cnid != dids[checked]) { //NOSONAR c:S836: ll_fetch_entries() answers no more names than were asked, and dids holds the directory of each
            break;
        }

        if (results[checked]) {
            ret = results[checked];
        } else if (!(entries[checked].valid & kFPNodeIDBit)) {
            ret = -EIO;
        } else if (!entries[checked].isdir) {
            ret = -ENOTDIR;
        }
    }

    store_walked(volume, dids, names, entries, results, checked, sent);

    if (ret == 0) {
        *e = entries[checked - 1]; //NOSONAR c:S3519: ll_fetch_entries() answers one name at least or fails, so checked is 1 or more
        *did = dids[checked - 1];
        *p = rests[checked - 1]; //NOSONAR c:S836: rests holds the rest of the path after each name asked
    }

    return ret;
}

/* resolve_path()'s walks: the cache's answers first, the server's alone, or
 * the cache's alone */
#define WALK_CACHED 0
#define WALK_FRESH 1
#define WALK_CACHE_ONLY 2

/*!
 * @brief Walk a path to its parent's directory ID and its last component
 *
 * @param[in,out] volume      volume of the path
 * @param[in]     path        UTF-8 path, from the root
 * @param[out]    parent_did  receives the parent's directory ID
 * @param[out]    name        receives the last component
 * @param[in]     walk        WALK_CACHED, WALK_FRESH or WALK_CACHE_ONLY
 * @param[in,out] tally       counts the lookups in place of the cache's
 *                            counters, or NULL
 * @returns 0, or a negative errno, as dir_cache_resolve() gives them; 1 where
 *          WALK_CACHE_ONLY would ask the server
 */
static int resolve_path(struct afp_volume *volume, const char *path,
                        unsigned int *parent_did, char *name, int walk,
                        struct dir_cache_counts *tally)
{
    struct afp_dirent e;
    const char *p = path;
    unsigned int did = AFP_ROOT_DID;
    time_t now = volume->cache.clock();
    int cached = 0;
    int restarted = walk == WALK_FRESH;
    int ret;

    /* An empty path, macFUSE's "/(null)" cut to nothing, names nothing. */
    if (path != NULL && path[0] == '\0') {
        return -ENOENT;
    }

    if (path == NULL || path[0] != '/') {
        return -EINVAL;
    }

    while ((ret = next_component(volume, &p, name)) == 1) {
        unsigned int found = restarted ? 0
                             : lookup_at(volume, did, name, &e, now, tally)
                             & (DIR_CACHE_DID | DIR_CACHE_NEGATIVE);

        /* An absence under a cached ID may be a moved folder's. */
        if (found == DIR_CACHE_NEGATIVE && !cached) {
            return -ENOENT;
        }

        /* A file on the way may be another session's old object. */
        if (found == DIR_CACHE_DID && e.isdir) {
            cached = 1;
        } else if (walk == WALK_CACHE_ONLY) {
            return 1;
        } else {
            ret = fetch_directories(volume, &did, name, &p, &e, restarted);
            now = volume->cache.clock();

            /* A cached ID may name a folder another session moved. */
            if (ret == -ENOENT && cached && !restarted) {
                dir_cache_forget_path(volume, path);
                restarted = 1;
                cached = 0;
                did = AFP_ROOT_DID;
                p = path;
                continue;
            }

            if (ret) {
                return ret;
            }
        }

        /* A trailing slash names the last directory by name. */
        if (p[strspn(p, "/")] == '\0') {
            break;
        }

        did = e.cnid;
    }

    if (ret < 0) {
        return ret;
    }

    *parent_did = did;
    return 0;
}

/*!
 * @brief Resolve a path to its parent's directory ID and its last component
 *
 * The server answers the components the cache cannot, lapsed folders together;
 * one missing under a cached ID restarts the walk once, all fresh.
 *
 * @param[in,out] volume      volume of the path
 * @param[in]     path        UTF-8 path, from the root
 * @param[out]    parent_did  receives the parent's directory ID
 * @param[out]    name        receives the last component in the spelling
 *                            the cache keeps, AFPC_MAX_NAME_BYTES long;
 *                            empty for the root; a path that ends in a
 *                            slash gives its last directory's
 * @returns 0, or a negative errno: -ENOENT or -ENOTDIR on the parent's
 *          path, or for an empty path, -ENAMETOOLONG for a component the
 *          record does not hold or one not in ASCII the volume refuses,
 *          -EINVAL for a path that does not start at the root or a
 *          component the volume's encoding does not hold, -ENOMEM, or a
 *          fetch's error
 */
int dir_cache_resolve(struct afp_volume *volume, const char *path,
                      unsigned int *parent_did, char *name)
{
    return resolve_path(volume, path, parent_did, name, WALK_CACHED, NULL);
}

/*!
 * @brief Resolve a path from the cache's records alone
 *
 * @param[in,out] volume      volume of the path
 * @param[in]     path        UTF-8 path, from the root
 * @param[out]    parent_did  receives the parent's directory ID
 * @param[out]    name        receives the last component, as
 *                            dir_cache_resolve() gives it
 * @param[in,out] tally       counts the lookups in place of the cache's
 *                            counters
 * @returns 0, or a negative errno, as dir_cache_resolve() gives them, or 1
 *          where a component's record does not hold
 */
int dir_cache_resolve_cached(struct afp_volume *volume, const char *path,
                             unsigned int *parent_did, char *name,
                             struct dir_cache_counts *tally)
{
    return resolve_path(volume, path, parent_did, name, WALK_CACHE_ONLY,
                        tally);
}

/*!
 * @brief Resolve a path as dir_cache_resolve() does, reading every
 * component from the server
 *
 * For a listing refused under cached IDs, where a forget may leave a stale
 * ID below the first component the cache lacks.
 *
 * @param[in,out] volume      volume of the path
 * @param[in]     path        UTF-8 path, from the root
 * @param[out]    parent_did  receives the parent's directory ID
 * @param[out]    name        receives the last component, as
 *                            dir_cache_resolve() gives it
 * @returns 0, or a negative errno, as dir_cache_resolve() gives them
 */
int dir_cache_resolve_fresh(struct afp_volume *volume, const char *path,
                            unsigned int *parent_did, char *name)
{
    return resolve_path(volume, path, parent_did, name, WALK_FRESH, NULL);
}

/*!
 * @brief Forget a path and the directories on it
 *
 * For a request refused under a cached ID: the walk passes lapsed identities,
 * stops at the first name the cache lacks, and counts a removal from each
 * folder it reads.
 *
 * @param[in,out] volume  volume of the path
 * @param[in]     path    UTF-8 path, from the root
 */
void dir_cache_forget_path(struct afp_volume *volume, const char *path)
{
    struct dir_cache *c = &volume->cache;
    char component[AFPC_MAX_NAME_BYTES];
    const char *p = path;
    unsigned int did = AFP_ROOT_DID;
    uint64_t stamp;
    int more = 1;

    if (path == NULL || path[0] != '/') {
        return;
    }

    pthread_rwlock_wrlock(&c->lock);
    stamp = count_change(c);

    while (more == 1 && (more = next_component(volume, &p, component)) >= 0
            && component[0] != '\0') {
        struct dir_cache_entry *entry = find(c, did, component);
        c->removals[did % DIR_CACHE_CNID_SLOTS] = stamp;

        if (entry == NULL || entry->negative) {
            break;
        }

        did = entry->e.cnid;
        drop(c, entry);
    }

    pthread_rwlock_unlock(&c->lock);
}
