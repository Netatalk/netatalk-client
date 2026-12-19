/*
 *  rings.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief A server's rings of windows and of write-behind entries, and its
 *        spare quanta
 *
 * A server's reused entries and quanta, outside libafpclient's layers.
 * Lane: shared.
 * Northbound: the low and mid levels, shared lane, session layer and status.
 * Southbound: the DSI layer, fork list, reads ahead, writes behind and
 * test points.
 */

#include <sys/mman.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>

#include "afp_internal.h"
#include "forklist.h"
#include "rings.h"

#if defined(__SANITIZE_ADDRESS__)
#define RINGS_POISON 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define RINGS_POISON 1
#endif
#endif

#ifdef RINGS_POISON
#include <sanitizer/asan_interface.h>
#endif

/*!
 * @brief Mark a spare quantum unreadable for AddressSanitizer
 *
 * @param[in] quantum  the quantum
 * @param[in] size     its bytes
 */
static void poison(void *quantum, size_t size)
{
#ifdef RINGS_POISON
    __asan_poison_memory_region(quantum, size);
#else
    (void) quantum;
    (void) size;
#endif
}

/*!
 * @brief Clear a quantum's AddressSanitizer mark
 *
 * @param[in] quantum  the quantum
 * @param[in] size     its bytes
 */
static void unpoison(void *quantum, size_t size)
{
#ifdef RINGS_POISON
    __asan_unpoison_memory_region(quantum, size);
#else
    (void) quantum;
    (void) size;
#endif
}

/*!
 * @brief Make a server's rings and spare list, empty, and its own post
 *
 * @param[in,out] server  the server being set up, zeroed
 */
void rings_make(struct afp_server *server)
{
    pthread_mutex_init(&server->ahead_ring.lock, NULL);
    pthread_mutex_init(&server->behind_ring.lock, NULL);
    pthread_mutex_init(&server->spares.lock, NULL);
    afpc_dsi_post_init(&server->post, AFP_POST_SERVER);
}

/*!
 * @brief Free a server's entries, then unmap its spare quanta
 *
 * No other thread uses the server.
 *
 * @param[in,out] server  the server being freed
 */
void rings_free(struct afp_server *server)
{
    struct afp_ahead_ring *ahead = &server->ahead_ring;
    struct afp_behind_ring *behind = &server->behind_ring;

    for (unsigned int i = 0; i < ahead->made; i++) {
        pthread_cond_destroy(&ahead->entries[i]->claims);
        pthread_mutex_destroy(&ahead->entries[i]->lock);
        free(ahead->entries[i]);
    }

    for (unsigned int i = 0; i < behind->made; i++) {
        free(behind->entries[i]);
    }

    rings_quanta_free(server->spares.spare, server->spares.count);
    pthread_mutex_destroy(&server->spares.lock);
    pthread_mutex_destroy(&behind->lock);
    pthread_mutex_destroy(&ahead->lock);
}

/*!
 * @brief Set the mount's counts, which size its entries and cap its spares
 *
 * Called once, before the mount runs.
 *
 * @param[in,out] server       the mount's server
 * @param[in]     readahead    a window's places and the spares kept, at most
 *                             AFP_SPARES; 0 keeps one spare
 * @param[in]     writebehind  a write-behind entry's writes on their way
 */
void rings_set_counts(struct afp_server *server, unsigned int readahead,
                      unsigned int writebehind)
{
    server->spares.readahead = readahead;
    server->spares.writebehind = writebehind;
}

/*!
 * @brief A name's 64-bit FNV-1a hash, which matches a write-behind entry's
 *        file where a fork has no node ID
 *
 * @param[in] name  the name, in the directory cache's form
 * @returns the hash
 */
uint64_t rings_name_hash(const char *name)
{
    uint64_t h = UINT64_C(14695981039346656037);

    for (const unsigned char *p = (const unsigned char *) name; *p; p++) {
        h ^= *p;
        h *= UINT64_C(1099511628211);
    }

    return h;
}

/*!
 * @brief A ring's lowest free number, or the next to make
 *
 * The caller holds the ring's lock.
 *
 * @param[in] keys  the ring's keys
 * @param[in] made  the entries it has made
 * @returns the number, made where every entry made is taken
 */
static unsigned int free_number(const uint32_t *keys, unsigned int made)
{
    unsigned int n = 0;

    while (n < made && keys[n] != 0) {
        n++;
    }

    return n;
}

/*!
 * @brief Step a scan of a ring to its next taken entry, from a number
 *
 * The caller holds the ring's lock. The scan ends once it has met the count
 * taken, so it reads keys up to the highest number taken alone.
 *
 * @param[in]     keys   the ring's keys
 * @param[in]     made   the entries it has made
 * @param[in]     taken  its count of taken entries
 * @param[in,out] i      the number to read from, then the entry's
 * @param[in,out] seen   the taken entries the scan has met
 * @returns 1 with i a taken entry's, 0 at the scan's end
 */
static int next_taken(const uint32_t *keys, unsigned int made,
                      unsigned int taken, unsigned int *i, unsigned int *seen)
{
    for (; *i < made && *seen < taken; (*i)++) {
        if (keys[*i] != 0) {
            (*seen)++;
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief The key of a fork's entry
 *
 * @param[in] cnid  the fork's node ID, or 0
 * @returns the node ID, or for none 1, the root's parent's: never 0, which
 *          marks a free entry
 */
static uint32_t key_of(uint32_t cnid)
{
    return cnid != 0 ? cnid : 1;
}

/*!
 * @brief A place's take hook: a quantum of its window's quantum
 *
 * @param[in,out] server  the server the reply comes from
 * @param[in]     arg     the place's window
 * @returns the quantum, or NULL without memory
 */
static void *take_for_place(struct afp_server *server, void *arg)
{
    const struct afp_window *w = arg;
    return rings_quantum_take(server, w->quantum);
}

/*!
 * @brief Make a window of the mount's readahead places, each place's buffer
 *        taking its quantum through the hook
 *
 * @param[in,out] server  the server
 * @param[in]     number  its number in the read-ahead ring
 * @returns the window, or NULL where its memory, lock or condition fails
 */
static struct afp_window *make_window(struct afp_server *server,
                                      unsigned int number)
{
    unsigned int places = server->spares.readahead;
    struct afp_window *w;

    if (afpc_point(AFPC_POINT_ENTRY_MAKE, &server->ahead_ring) != 0) {
        return NULL;
    }

    w = calloc(1, sizeof(*w) + places * sizeof(w->places[0]));

    if (!w) {
        return NULL;
    }

    if (pthread_mutex_init(&w->lock, NULL) != 0) {
        free(w);
        return NULL;
    }

    if (pthread_cond_init(&w->claims, NULL) != 0) {
        pthread_mutex_destroy(&w->lock);
        free(w);
        return NULL;
    }

    w->number = number;
    w->server = server;
    afpc_dsi_post_init(&w->post, number);

    for (unsigned int i = 0; i < places; i++) {
        w->places[i].rx.take = take_for_place;
        w->places[i].rx.take_arg = w;
    }

    return w;
}

/*!
 * @brief Make a write-behind entry with the records of the mount's
 *        writebehind writes
 *
 * @param[in,out] server  the server
 * @param[in]     number  its number in the write-behind ring
 * @returns the entry, or NULL without memory
 */
static struct afp_behind *make_behind(struct afp_server *server,
                                      unsigned int number)
{
    unsigned int writes = server->spares.writebehind;
    struct afp_behind *e;

    if (afpc_point(AFPC_POINT_ENTRY_MAKE, &server->behind_ring) != 0) {
        return NULL;
    }

    e = calloc(1, sizeof(*e) + writes * sizeof(e->writes[0]));

    if (e) {
        e->number = number;
        afpc_dsi_post_init(&e->post, AFP_POST_BEHIND + number);
    }

    return e;
}

/*!
 * @brief Take an open window for a fork: the read-ahead ring's lowest free
 *        entry, or one made at its first need
 *
 * Its quantum is the connection's as the take reads it under the ring's lock,
 * which a reconnect's close of every window also takes.
 *
 * @param[in,out] server   the fork's server
 * @param[in]     cnid     the fork's node ID
 * @param[in]     stamp    the file's date and length the window opens on
 * @param[in]     forkid   the fork's number
 * @param[in]     session  the session that gave it
 * @returns the window, or NULL where every entry is taken, the make fails or
 *          no session gave a quantum
 */
struct afp_window *rings_window_take(struct afp_server *server, uint32_t cnid,
                                     const struct afp_stamp *stamp,
                                     unsigned short forkid,
                                     unsigned int session)
{
    struct afp_ahead_ring *ring = &server->ahead_ring;
    struct afp_window *w = NULL;
    unsigned int quantum;
    unsigned int n;
    afpc_point(AFPC_POINT_RING_LOCK, ring);
    pthread_mutex_lock(&ring->lock);
    quantum = __atomic_load_n(&server->quantum, __ATOMIC_RELAXED);

    if (quantum == 0) {
        pthread_mutex_unlock(&ring->lock);
        return NULL;
    }

    n = free_number(ring->keys, ring->made);

    if (n < ring->made) {
        w = ring->entries[n];
    } else if (n < AFP_RING_ENTRIES) {
        w = make_window(server, n);

        if (w) {
            ring->entries[n] = w;
            __atomic_store_n(&ring->made, n + 1, __ATOMIC_RELAXED);
        }
    }

    if (w) {
        __atomic_store_n(&ring->keys[n], key_of(cnid), __ATOMIC_RELEASE);
        __atomic_store_n(&w->stamp.mod_ns, stamp->mod_ns, __ATOMIC_RELAXED);
        __atomic_store_n(&w->stamp.size, stamp->size, __ATOMIC_RELAXED);
        w->quantum = quantum;
        w->forkid = forkid;
        w->session = session;
        __atomic_store_n(&w->gate, DSI_GATE_OPEN, __ATOMIC_RELEASE);
        __atomic_store_n(&ring->taken, ring->taken + 1, __ATOMIC_RELEASE);
    }

    pthread_mutex_unlock(&ring->lock);
    return w;
}

/*!
 * @brief Give a window back to its ring once its last reference has dropped
 *
 * @param[in,out] server  the window's server
 * @param[in]     w       the window, its places free
 */
void rings_window_give(struct afp_server *server, struct afp_window *w)
{
    struct afp_ahead_ring *ring = &server->ahead_ring;
    pthread_mutex_lock(&ring->lock);
    __atomic_store_n(&ring->keys[w->number], 0, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->taken, ring->taken - 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&ring->lock);
}

/*!
 * @brief A window of the read-ahead ring by its number, its post's
 *
 * @param[in] server  the server
 * @param[in] number  a number the ring has made, which lives as the server does
 * @returns the window
 */
struct afp_window *rings_window(struct afp_server *server, unsigned int number)
{
    return server->ahead_ring.entries[number];
}

/*!
 * @brief Whether a window's stamp holds a reply's date and length
 *
 * @param[in] w       the window
 * @param[in] values  the reply's values
 * @returns 1 when both are the stamp's
 */
static int stamp_holds(const struct afp_window *w,
                       const struct afp_stamp *values)
{
    return __atomic_load_n(&w->stamp.mod_ns, __ATOMIC_RELAXED)
           == values->mod_ns
           && __atomic_load_n(&w->stamp.size, __ATOMIC_RELAXED)
           == values->size;
}

/*!
 * @brief Close a window, adding it to a closer's set where it was open
 *
 * @param[in,out] w       the window
 * @param[in]     values  rings_close()'s values, or NULL
 * @param[in]     grown   rings_close()'s grown length
 * @param[in,out] set     the closer's set
 */
static void close_into(struct afp_window *w, const struct afp_stamp *values,
                       uint64_t grown, uint64_t *set)
{
    if (rings_window_open(w)) {
        set[w->number / 64U] |= UINT64_C(1) << (w->number % 64U);
    }

    rings_close(w, values, grown);
}

/*!
 * @brief Close the taken windows of a node ID, or every one, under the ring's
 *        lock
 *
 * With values, a window whose stamp holds them closes nothing, and a closed
 * one takes them too.
 *
 * @param[in,out] ring    the read-ahead ring, locked
 * @param[in]     cnid    the file's node ID, or 0 for every window
 * @param[in]     values  a reply's date and length, or NULL
 * @param[in]     grown   with no values, a length the stamps rise to, or 0
 * @param[in,out] set     gains the windows this closes
 */
static void close_matched(struct afp_ahead_ring *ring, uint32_t cnid,
                          const struct afp_stamp *values, uint64_t grown,
                          uint64_t *set)
{
    unsigned int seen = 0;

    for (unsigned int i = 0;
            next_taken(ring->keys, ring->made, ring->taken, &i, &seen); i++) {
        if ((cnid == 0 || ring->keys[i] == cnid)
                && (!values || !stamp_holds(ring->entries[i], values))) {
            close_into(ring->entries[i], values, grown, set);
        }
    }
}

/*!
 * @brief Close a file's windows: each whose stamp differs from a reply's
 *        date and length, or each at a change this mount made
 *
 * @param[in,out] server  the file's server
 * @param[in]     cnid    the file's node ID, or 0 for a file with none, whose
 *                        change closes every window and whose values none
 * @param[in]     values  the reply's date and length, or NULL for a change
 * @param[in]     grown   for a change, the fork's recorded length, which a
 *                        shorter stamp rises to, or 0
 * @param[in,out] set     gains the windows closed, for rings_queue_closed()
 */
void rings_close_file(struct afp_server *server, uint32_t cnid,
                      const struct afp_stamp *values, uint64_t grown,
                      uint64_t *set)
{
    struct afp_ahead_ring *ring = &server->ahead_ring;

    /* Loaded after the change: a window taken since asks after it. */
    if ((values && cnid == 0) || rings_windows_taken(server) == 0) {
        return;
    }

    afpc_point(AFPC_POINT_RING_LOCK, ring);
    pthread_mutex_lock(&ring->lock);
    close_matched(ring, cnid, values, grown, set);
    pthread_mutex_unlock(&ring->lock);
}

/*!
 * @brief Close the windows of a node ID that a write's answer reaches, the
 *        others' stamps raised to the grown length
 *
 * @param[in,out] server   the file's server
 * @param[in]     cnid     the file's node ID, other than 0
 * @param[in]     from     the write's first byte
 * @param[in]     to       the byte past its last
 * @param[in]     grown    the fork's recorded length
 * @param[in]     reached  the read-ahead policy's rule of which it reaches
 * @param[in,out] set      gains the windows closed
 */
void rings_close_written(struct afp_server *server, uint32_t cnid,
                         uint64_t from, uint64_t to, uint64_t grown,
                         rings_window_rule reached, uint64_t *set)
{
    struct afp_ahead_ring *ring = &server->ahead_ring;
    unsigned int seen = 0;

    if (rings_windows_taken(server) == 0) {
        return;
    }

    afpc_point(AFPC_POINT_RING_LOCK, ring);
    pthread_mutex_lock(&ring->lock);

    for (unsigned int i = 0;
            next_taken(ring->keys, ring->made, ring->taken, &i, &seen); i++) {
        struct afp_window *w = ring->entries[i];

        if (ring->keys[i] != cnid) {
            continue;
        }

        if (reached(w, from, to)) {
            close_into(w, NULL, grown, set);
        } else {
            afp_raise(&w->stamp.size, grown);
        }
    }

    pthread_mutex_unlock(&ring->lock);
}

/*!
 * @brief Close every window, for a reconnect, whatever the ring's count
 *
 * A window taken after the scan reads the new connection's quantum under the
 * same lock.
 *
 * @param[in,out] server  the server
 * @param[in,out] set     gains the windows closed
 */
void rings_close_every(struct afp_server *server, uint64_t *set)
{
    struct afp_ahead_ring *ring = &server->ahead_ring;
    afpc_point(AFPC_POINT_RING_LOCK, ring);
    pthread_mutex_lock(&ring->lock);
    close_matched(ring, 0, NULL, 0, set);
    pthread_mutex_unlock(&ring->lock);
}

/*!
 * @brief Close both files' windows at an exchange, each keyed again by the
 *        node ID its fork takes
 *
 * A node ID the exchange did not learn closes every window.
 *
 * @param[in,out] server  the files' server
 * @param[in]     a       one file's node ID, or 0
 * @param[in]     b       the other's, or 0
 * @param[in]     swap    1 where a moved fork takes the other's node ID, 0
 *                        where it takes none
 * @param[in,out] set     gains the windows closed
 */
void rings_exchange_windows(struct afp_server *server, uint32_t a, uint32_t b,
                            int swap, uint64_t *set)
{
    struct afp_ahead_ring *ring = &server->ahead_ring;
    unsigned int seen = 0;

    if (rings_windows_taken(server) == 0) {
        return;
    }

    afpc_point(AFPC_POINT_RING_LOCK, ring);
    pthread_mutex_lock(&ring->lock);

    for (unsigned int i = 0;
            next_taken(ring->keys, ring->made, ring->taken, &i, &seen); i++) {
        uint32_t key = ring->keys[i];

        if ((a != 0 && key == a) || (b != 0 && key == b)) {
            __atomic_store_n(&ring->keys[i],
                             swap ? key_of(key == a ? b : a) : 1,
                             __ATOMIC_RELEASE);
            close_into(ring->entries[i], NULL, 0, set);
        } else if (a == 0 || b == 0) {
            close_into(ring->entries[i], NULL, 0, set);
        }
    }

    pthread_mutex_unlock(&ring->lock);
}

/*!
 * @brief Order two copied entries by key
 *
 * @param[in] x  one copy's record
 * @param[in] y  the other's
 * @returns below, at or above 0 as x's key is below, at or above y's
 */
static int by_key(const void *x, const void *y)
{
    const struct afp_ring_key *a = x;
    const struct afp_ring_key *b = y;
    return (a->key > b->key) - (a->key < b->key);
}

/*!
 * @brief The first record of a key in a copy sorted by key
 *
 * @param[in] keys   the copy's records
 * @param[in] count  their count
 * @param[in] key    the key
 * @returns the record's index, or where the key's run would start
 */
unsigned int rings_key_find(const struct afp_ring_key *keys,
                            unsigned int count, uint32_t key)
{
    unsigned int lo = 0;
    unsigned int hi = count;

    while (lo < hi) {
        unsigned int mid = lo + (hi - lo) / 2U;

        if (keys[mid].key < key) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }

    return lo;
}

/*!
 * @brief Copy the taken windows' keys and numbers, sorted by key, for a pass
 *        that closes the windows of many files
 *
 * @param[in]  server  the server
 * @param[out] copy    receives the copy, AFP_RING_ENTRIES long
 * @returns the windows copied
 */
unsigned int rings_copy_windows(struct afp_server *server,
                                struct afp_ring_key *copy)
{
    struct afp_ahead_ring *ring = &server->ahead_ring;
    unsigned int n = 0;

    if (rings_windows_taken(server) == 0) {
        return 0;
    }

    afpc_point(AFPC_POINT_RING_LOCK, ring);
    pthread_mutex_lock(&ring->lock);

    for (unsigned int i = 0;
            next_taken(ring->keys, ring->made, ring->taken, &i, &n); i++) {
        copy[n - 1].key = ring->keys[i];
        copy[n - 1].number = i;
    }

    pthread_mutex_unlock(&ring->lock);
    qsort(copy, n, sizeof(*copy), by_key);
    return n;
}

/*!
 * @brief Close from a copy the windows of a node ID whose stamp differs from
 *        a reply's date and length, writing them in
 *
 * A window given back since the copy takes a stamp and a gate its next take
 * writes again.
 *
 * @param[in,out] server  the server
 * @param[in]     copy    rings_copy_windows()'s copy
 * @param[in]     count   its records
 * @param[in]     cnid    the reply's node ID
 * @param[in]     values  its date and length
 * @param[in,out] set     gains the windows closed
 */
void rings_close_copied(struct afp_server *server,
                        const struct afp_ring_key *copy, unsigned int count,
                        uint32_t cnid, const struct afp_stamp *values,
                        uint64_t *set)
{
    for (unsigned int lo = rings_key_find(copy, count, cnid);
            lo < count && copy[lo].key == cnid; lo++) {
        struct afp_window *w = server->ahead_ring.entries[copy[lo].number];

        if (!stamp_holds(w, values)) {
            close_into(w, values, 0, set);
        }
    }
}

/*!
 * @brief Queue the posts of the windows a closer closed, with one wake
 *
 * The closer calls it once it has let its locks go.
 *
 * @param[in,out] server  the server
 * @param[in]     set     the windows closed, AFP_WINDOW_SET_WORDS long
 */
void rings_queue_closed(struct afp_server *server, const uint64_t *set)
{
    struct dsi_post *posts[AFP_RING_ENTRIES];
    size_t count = 0;

    for (unsigned int word = 0; word < AFP_WINDOW_SET_WORDS; word++) {
        for (uint64_t bits = set[word]; bits != 0; bits &= bits - 1) {
            unsigned int n = word * 64U + (unsigned int) __builtin_ctzll(bits);
            posts[count++] = &server->ahead_ring.entries[n]->post;
        }
    }

    if (count > 0) {
        afpc_dsi_post_queue(server, posts, count);
    }
}

/*!
 * @brief Write a write-behind entry's key and name from its fork's record
 *
 * The caller holds the fork's open-fork list lock and the ring's lock.
 *
 * @param[in,out] ring  the write-behind ring
 * @param[in]     n     the entry's number
 * @param[in]     fp    the fork
 * @param[in]     hash  rings_name_hash() of the fork's name
 */
static void name_entry(struct afp_behind_ring *ring, unsigned int n,
                       const struct afp_file_info *fp, uint64_t hash)
{
    __atomic_store_n(&ring->keys[n],
                     key_of(__atomic_load_n(&fp->cnid, __ATOMIC_RELAXED)),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&ring->names[n].did, fp->did, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->names[n].hash, hash, __ATOMIC_RELEASE);
}

/*!
 * @brief Take a write-behind entry for a fork, keyed by its node ID, directory
 *        and name: the ring's lowest free entry, or one made at its first need
 *
 * @param[in,out] server  the fork's server
 * @param[in,out] fp      the fork, which holds no entry
 * @param[in]     hash    rings_name_hash() of its name
 * @returns the entry, or NULL where every entry is taken or the make fails
 */
struct afp_behind *rings_behind_take(struct afp_server *server,
                                     struct afp_file_info *fp, uint64_t hash)
{
    struct afp_behind_ring *ring = &server->behind_ring;
    struct afp_behind *e = NULL;
    unsigned int n;
    pthread_mutex_lock(&ring->lock);
    n = free_number(ring->keys, ring->made);

    if (n < ring->made) {
        e = ring->entries[n];
    } else if (n < AFP_RING_ENTRIES) {
        e = make_behind(server, n);

        if (e) {
            ring->entries[n] = e;
            __atomic_store_n(&ring->made, n + 1, __ATOMIC_RELAXED);
        }
    }

    if (e) {
        name_entry(ring, n, fp, hash);
        e->fork = fp;
        __atomic_store_n(&fp->behind, e, __ATOMIC_RELEASE);
        __atomic_store_n(&ring->taken, ring->taken + 1, __ATOMIC_RELEASE);
    }

    pthread_mutex_unlock(&ring->lock);
    return e;
}

/*!
 * @brief Give a fork's write-behind entry back, the fork holding no byte and
 *        each of its writes answered
 *
 * @param[in,out] server  the fork's server
 * @param[in,out] fp      the fork, whose send turn the caller holds
 */
void rings_behind_give(struct afp_server *server, struct afp_file_info *fp)
{
    struct afp_behind_ring *ring = &server->behind_ring;
    struct afp_behind *e = __atomic_load_n(&fp->behind, __ATOMIC_RELAXED);
    pthread_mutex_lock(&ring->lock);
    __atomic_store_n(&ring->keys[e->number], 0, __ATOMIC_RELEASE);
    __atomic_store_n(&e->end, 0, __ATOMIC_RELAXED);
    e->fork = NULL;
    __atomic_store_n(&fp->behind, NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->taken, ring->taken - 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&ring->lock);
}

/*!
 * @brief Write a fork's write-behind entry's key and name again from its
 *        record, after a rename or an exchange rewrote the record
 *
 * The caller holds the fork's open-fork list lock.
 *
 * @param[in,out] server  the fork's server
 * @param[in]     fp      the fork, with or without an entry
 * @param[in]     hash    rings_name_hash() of its new name, or NULL where its
 *                        name stands
 */
void rings_behind_rewrite(struct afp_server *server,
                          const struct afp_file_info *fp, const uint64_t *hash)
{
    struct afp_behind_ring *ring = &server->behind_ring;
    const struct afp_behind *e;
    pthread_mutex_lock(&ring->lock);
    e = __atomic_load_n(&fp->behind, __ATOMIC_RELAXED);

    if (e) {
        name_entry(ring, e->number, fp,
                   hash ? *hash : ring->names[e->number].hash);
    }

    pthread_mutex_unlock(&ring->lock);
}

/*!
 * @brief Whether a taken write-behind entry is a drain's file's
 *
 * A fork with no node ID, the entry's or the drain's, is its directory's.
 *
 * @param[in] ring  the write-behind ring, locked
 * @param[in] n     the entry's number
 * @param[in] file  the drain's file
 * @returns 1 where it is
 */
static int behind_matches(const struct afp_behind_ring *ring, unsigned int n,
                          const struct afp_behind_file *file)
{
    uint32_t key = ring->keys[n];

    if (file->cnid != 0 && key == file->cnid) {
        return 1;
    }

    return ring->names[n].did == file->did
           && (key == 1 || (file->cnid == 0 && (file->hash == 0
                                                || ring->names[n].hash
                                                == file->hash)));
}

/*!
 * @brief Take a reference on the fork of each write-behind entry of a file
 *
 * @param[in,out] server  the file's server
 * @param[in]     file    the file
 * @param[out]    forks   receives the forks, AFP_RING_ENTRIES long
 * @returns the forks referenced
 */
unsigned int rings_behind_refs(struct afp_server *server,
                               const struct afp_behind_file *file,
                               struct afp_file_info **forks)
{
    struct afp_behind_ring *ring = &server->behind_ring;
    unsigned int seen = 0;
    unsigned int n = 0;
    afpc_point(AFPC_POINT_RING_LOCK, ring);
    pthread_mutex_lock(&ring->lock);

    for (unsigned int i = 0;
            next_taken(ring->keys, ring->made, ring->taken, &i, &seen); i++) {
        if (behind_matches(ring, i, file)) {
            forks[n] = ring->entries[i]->fork;
            fork_record_get(forks[n++]);
        }
    }

    pthread_mutex_unlock(&ring->lock);
    return n;
}

/*!
 * @brief Take a reference on the fork that holds a write-behind entry, by the
 *        entry's post's number
 *
 * @param[in,out] server  the server
 * @param[in]     number  the post's number, of an entry the ring has made
 * @returns the fork, or NULL for an entry given back
 */
struct afp_file_info *rings_behind_fork(struct afp_server *server,
                                        unsigned int number)
{
    struct afp_behind_ring *ring = &server->behind_ring;
    struct afp_file_info *fp;
    pthread_mutex_lock(&ring->lock);
    fp = ring->entries[number - AFP_POST_BEHIND]->fork;

    if (fp) {
        fork_record_get(fp);
    }

    pthread_mutex_unlock(&ring->lock);
    return fp;
}

/*!
 * @brief Queue the post of every taken write-behind entry, as one set
 *
 * @param[in,out] server  the server
 */
void rings_queue_behind(struct afp_server *server)
{
    struct afp_behind_ring *ring = &server->behind_ring;
    struct dsi_post *posts[AFP_RING_ENTRIES];
    unsigned int seen = 0;
    size_t count = 0;
    pthread_mutex_lock(&ring->lock);

    for (unsigned int i = 0;
            next_taken(ring->keys, ring->made, ring->taken, &i, &seen); i++) {
        posts[count++] = &ring->entries[i]->post;
    }

    pthread_mutex_unlock(&ring->lock);

    if (count > 0) {
        afpc_dsi_post_queue(server, posts, count);
    }
}

/*!
 * @brief Copy the taken write-behind entries whose forks raise a length,
 *        their keys sorted, for a stat's or a listing's lengths
 *
 * A taken entry's fork is live under the ring's lock, as its free gives the
 * entry back first.
 *
 * @param[in]  server  the server
 * @param[in]  raises  the write-behind policy's rule for a fork
 * @param[out] copy    receives the copy
 */
void rings_copy_behind(struct afp_server *server, rings_behind_rule raises,
                       struct afp_behind_copy *copy)
{
    struct afp_behind_ring *ring = &server->behind_ring;
    unsigned int seen = 0;
    copy->count = 0;
    pthread_mutex_lock(&ring->lock);

    for (unsigned int i = 0;
            next_taken(ring->keys, ring->made, ring->taken, &i, &seen); i++) {
        if (raises(ring->entries[i]->fork)) {
            copy->keys[copy->count].key = ring->keys[i];
            copy->keys[copy->count++].number = i;
            copy->names[i] = ring->names[i];
            copy->ends[i] = __atomic_load_n(&ring->entries[i]->end,
                                            __ATOMIC_RELAXED);
        }
    }

    pthread_mutex_unlock(&ring->lock);
    qsort(copy->keys, copy->count, sizeof(copy->keys[0]), by_key);
}

/*!
 * @brief Map a quantum of its own
 *
 * @param[in] server  the server it serves
 * @param[in] size    its bytes
 * @returns the quantum, or NULL without memory
 */
static void *map_quantum(struct afp_server *server, size_t size)
{
    void *quantum;

    if (afpc_point(AFPC_POINT_QUANTUM_MAP, server) != 0) {
        return NULL;
    }

    quantum = mmap(NULL, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (quantum == MAP_FAILED) {
        return NULL;
    }

#ifdef MADV_NOHUGEPAGE
    /* An unmap under a huge page over merged neighbours leaves it charged;
     * a kernel without huge pages refuses the mark. */
    (void) madvise(quantum, size, MADV_NOHUGEPAGE);
#endif
    return quantum;
}

/*!
 * @brief Take a quantum: the spare given back last, or a new one where the
 *        list is empty or its top is of another size, which is unmapped
 *
 * @param[in,out] server  the server
 * @param[in]     size    the quantum's bytes
 * @returns the quantum, or NULL without memory
 */
void *rings_quantum_take(struct afp_server *server, size_t size)
{
    struct afp_spares *list = &server->spares;
    struct afp_spare top = { NULL, 0 };
    afpc_point(AFPC_POINT_QUANTUM_TAKE, server);
    pthread_mutex_lock(&list->lock);

    if (list->count > 0) {
        top = list->spare[--list->count];
    }

    pthread_mutex_unlock(&list->lock);

    if (top.quantum && top.size == size) {
        unpoison(top.quantum, size);
        return top.quantum;
    }

    if (top.quantum) {
        rings_quanta_free(&top, 1);
    }

    return map_quantum(server, size);
}

/*!
 * @brief Give quanta back to the spare list, up to its cap
 *
 * Each is poisoned before the lock, so no take meets a half-poisoned spare.
 *
 * @param[in,out] server  the server
 * @param[in,out] quanta  the giver's quanta; those the list leaves stay at the
 *                        start, the giver's to free once its locks are let go
 * @param[in]     count   quanta in quanta
 * @returns the quanta the list leaves
 */
unsigned int rings_quanta_give(struct afp_server *server,
                               struct afp_spare *quanta, unsigned int count)
{
    struct afp_spares *list = &server->spares;
    /* A mount that reads nothing ahead keeps one, a held run's. */
    const unsigned int cap = list->readahead > 0 ? list->readahead : 1;

    if (count == 0) {
        return 0;
    }

    for (unsigned int i = 0; i < count; i++) {
        poison(quanta[i].quantum, quanta[i].size);
    }

    pthread_mutex_lock(&list->lock);

    while (count > 0 && list->count < cap) {
        list->spare[list->count++] = quanta[--count];
    }

    pthread_mutex_unlock(&list->lock);
    return count;
}

/*!
 * @brief Unmap quanta: every free of a quantum
 *
 * @param[in] quanta  the quanta
 * @param[in] count   quanta in quanta
 */
void rings_quanta_free(const struct afp_spare *quanta, unsigned int count)
{
    for (unsigned int i = 0; i < count; i++) {
        afpc_point(AFPC_POINT_QUANTUM_UNMAP, quanta[i].quantum);
        unpoison(quanta[i].quantum, quanta[i].size);
        munmap(quanta[i].quantum, quanta[i].size);
    }
}
