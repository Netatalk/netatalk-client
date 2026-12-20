/*
 *  ahead.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief An open data fork's reads ahead: its window of quanta
 *
 * Part of libafpclient's low level: the reads ahead.
 * Lane: data.
 * Northbound: the mid and low levels, deferred sender, directory cache and
 * rings.
 * Southbound: the protocol and DSI layers, shared lane and session layer.
 */

#include <pthread.h>
#include <stdint.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "ahead.h"
#include "did.h"
#include "rings.h"

/* A read, or a run of reads in a row, this long opens a window */
#define AHEAD_MIN_RUN (64U * 1024U)

/* How a read closed its window: the run goes on from it, or starts again */
#define AHEAD_ELSEWHERE 1
#define AHEAD_RUN_ENDS 2

/*! @brief A giver's quanta, for the spare list or the unmap */
struct giving {
    struct afp_spare quanta[AFP_SPARES];
    unsigned int count;
};

/*! @brief The read an opening's rule weighs */
struct opening {
    uint64_t at;        /*!< its first byte */
    uint64_t size;
    uint64_t before;    /*!< the bytes read in a row before it */
    uint64_t whole;     /*!< the prefetch's bytes */
    int apple;          /*!< whether another writer's gate refuses it */
};

/*!
 * @brief A window's place, counted from its first
 *
 * @param[in] w  the window
 * @param[in] k  the place's count from the first
 * @returns the place
 */
static struct afp_place *place_at(struct afp_window *w, uint64_t k)
{
    return &w->places[(w->first + k) % w->readahead];
}

/*!
 * @brief The places a window has claimed, from its start to its next offset
 *
 * @param[in] w  the window
 * @returns the count
 */
static uint64_t places_used(const struct afp_window *w)
{
    return (w->next - w->start + w->quantum - 1) / w->quantum;
}

/*!
 * @brief Whether a window has room for a claim below its reach and length
 *
 * @param[in] w  the window, under its lock
 * @returns 1 where it has
 */
static int room(const struct afp_window *w)
{
    uint64_t end = w->reach < w->length ? w->reach : w->length;
    return w->next < end && places_used(w) < w->readahead;
}

/*!
 * @brief Hand a place's quantum to its giver
 *
 * @param[in]     w  the window
 * @param[in,out] p  the place, whose call is done or given up
 * @param[in,out] g  the giver
 */
static void give_quantum(const struct afp_window *w, struct afp_place *p,
                         struct giving *g)
{
    if (p->rx.data) {
        g->quanta[g->count].quantum = p->rx.data;
        g->quanta[g->count].size = w->quantum;
        g->count++;
        p->rx.data = NULL;
    }
}

/*!
 * @brief Give back a closed window's asked places that no reader references
 *
 * Each call is given up first: no reply may fill a quantum given back. A
 * claimed place is its sender's.
 *
 * @param[in,out] w  the window, under its lock
 * @param[in,out] g  the giver
 */
static void give_back(struct afp_window *w, struct giving *g)
{
    for (uint64_t k = places_used(w); k-- > 0;) {
        struct afp_place *p = place_at(w, k);

        if (p->state == AFP_PLACE_ASKED && p->readers == 0) {
            afp_call_give_up(&p->call);
            give_quantum(w, p, g);
            p->state = AFP_PLACE_FREE;
        }
    }
}

/*!
 * @brief Free a window's first places whose bytes have all been given
 *
 * @param[in,out] w  the window, under its lock
 * @param[in,out] g  the giver
 */
static void slide(struct afp_window *w, struct giving *g)
{
    while (w->start < w->next) {
        struct afp_place *p = place_at(w, 0);

        if (p->state != AFP_PLACE_ASKED || !p->read || p->readers > 0
                || p->given < p->rx.size || p->furthest < p->rx.size) {
            break;
        }

        give_quantum(w, p, g);
        p->state = AFP_PLACE_FREE;
        w->first = (w->first + 1) % w->readahead;
        __atomic_store_n(&w->start, p->at + p->len, __ATOMIC_RELAXED);
    }
}

/*!
 * @brief Drop a reference on a window
 *
 * The last reference drops on a closed window: every place goes back.
 *
 * @param[in,out] w  the window, under its lock
 * @param[in,out] g  the giver
 * @returns 1 for the last reference, else 0
 */
static int drop(struct afp_window *w, struct giving *g)
{
    w->refs--;

    if (!rings_window_open(w)) {
        give_back(w, g);
    }

    return w->refs == 0;
}

/*!
 * @brief Let a window's lock go, giving the spare list the giver's quanta first
 *
 * @param[in,out] w     the window, under its lock
 * @param[in,out] g     the giver, left holding the quanta the list did not take
 * @param[in]     last  drop()'s answer for the last reference
 */
static void let_go(struct afp_window *w, struct giving *g, int last)
{
    g->count = rings_quanta_give(w->server, g->quanta, g->count);

    /* Every write's answer closes the entry's next window until its opener
     * sets its length. */
    if (last) {
        __atomic_store_n(&w->length, 0, __ATOMIC_RELAXED);
    }

    pthread_mutex_unlock(&w->lock);

    if (last) {
        rings_window_give(w->server, w);
    }
}

/*!
 * @brief Unmap a giver's quanta, once it holds no lock of a window or a fork
 *
 * @param[in,out] g  the giver
 */
static void unmap(struct giving *g)
{
    rings_quanta_free(g->quanta, g->count);
    g->count = 0;
}

/*!
 * @brief Claim a free place for its offset, with the claim's reference
 *
 * @param[in,out] w   the window, under its lock
 * @param[in,out] p   the place, free
 * @param[in]     at  its offset, from the window's start in whole quanta
 * @returns the place
 */
static struct afp_place *claim(struct afp_window *w, struct afp_place *p,
                               uint64_t at)
{
    uint64_t rest = w->length + 1 - at;
    p->state = AFP_PLACE_CLAIMED;
    p->read = 0;
    p->at = at;
    p->len = rest < w->quantum ? rest : w->quantum;
    p->given = 0;
    p->furthest = 0;
    p->rx.data = NULL;
    p->rx.size = 0;
    p->rx.maxsize = (unsigned int) p->len;
    p->rx.errorcode = 0;
    w->refs++;

    if (p->at + p->len > w->next) {
        __atomic_store_n(&w->next, p->at + p->len, __ATOMIC_RELAXED);
    }

    return p;
}

/*!
 * @brief End a place's claim with its send's result
 *
 * @param[in,out] w   the window, under its lock
 * @param[in,out] p   the claimed place
 * @param[in]     rc  its send's result, or AFP_NEVER_LEFT for one unsent
 * @param[in,out] g   the giver
 * @returns drop()'s answer
 */
static int end_claim(struct afp_window *w, struct afp_place *p, int rc,
                     struct giving *g)
{
    p->state = rc == 0 ? AFP_PLACE_ASKED : AFP_PLACE_FREE;
    pthread_cond_broadcast(&w->claims);
    return drop(w, g);
}

/*!
 * @brief Send a claimed place's FPReadExt, holding no lock
 *
 * @param[in]     w      the window, whose claim the caller holds
 * @param[in,out] p      the place
 * @param[in]     flags  the send's flags
 * @returns afp_readext_ask()'s result
 */
static int send_place(struct afp_window *w, struct afp_place *p,
                      unsigned char flags)
{
    afpc_point(AFPC_POINT_AHEAD_SEND, w);
    return afp_readext_ask(w->server, w->forkid, w->session, p->at, p->len,
                           &w->gate, flags, &p->call, &p->rx);
}

/*!
 * @brief Whether a window's post should bring the deferred sender's asks
 *
 * @param[in] w  the window, under its lock
 * @returns 1 where it should
 */
static int wants_asks(const struct afp_window *w)
{
    return rings_window_open(w) && !afp_server_writes_through(w->server)
           && room(w);
}

/*!
 * @brief The deferred sender's act on a window's post: its asks or give-back
 *
 * @param[in,out] server  the window's server
 * @param[in]     number  the window's number
 */
void ahead_ask(struct afp_server *server, unsigned int number)
{
    struct afp_window *w = rings_window(server, number);
    struct afp_place *claimed[AFP_SPARES];
    struct giving g = { .count = 0 };
    unsigned int count = 0;
    int last = 0;
    pthread_mutex_lock(&w->lock);
    afpc_point(AFPC_POINT_AHEAD_ASK, w);

    /* With no reference the entry is free, or its opener has not set it up:
     * every place is free, and a take may be writing its ring block. */
    if (w->refs == 0) {
        pthread_mutex_unlock(&w->lock);
        return;
    }

    if (!rings_window_open(w)) {
        give_back(w, &g);
    } else if (!afp_server_writes_through(server)) {
        while (room(w)) {
            uint64_t used = places_used(w);
            claimed[count++] = claim(w, place_at(w, used),
                                     w->start + used * w->quantum);
        }
    }

    for (unsigned int i = 0; i < count; i++) {
        int rc = AFP_NEVER_LEFT;

        if (rings_window_open(w) && !afp_server_writes_through(server)) {
            pthread_mutex_unlock(&w->lock);
            rc = send_place(w, claimed[i],
                            DSI_SEND_NO_RECONNECT | DSI_SEND_ASK_AHEAD);
            afpc_point(AFPC_POINT_AHEAD_SENT, w);
            pthread_mutex_lock(&w->lock);
        }

        last = end_claim(w, claimed[i], rc, &g);
    }

    let_go(w, &g, last);
    unmap(&g);
}

/*!
 * @brief The opening's rule: whether a read opens a window on a stamp
 *
 * @param[in] cnid    the fork's node ID
 * @param[in] writer  its "another writer" gate
 * @param[in] stamp   the stamp the opening chose
 * @param[in] read    the struct opening
 * @returns 1 to open
 */
static int opens(uint32_t cnid, int writer, const struct afp_stamp *stamp,
                 const void *read)
{
    const struct opening *o = read;
    /* No layer below checks the server's length: past off_t's end, which no
     * read reaches, a place's end would wrap. */
    return cnid != 0 && !(writer && o->apple)
           && stamp->size <= INT64_MAX
           && o->at + o->size < stamp->size
           && (o->size >= AHEAD_MIN_RUN || o->before >= AHEAD_MIN_RUN
               || (o->at == 0 && stamp->size <= o->whole));
}

/*!
 * @brief The closer's rule: whether a write's answer reaches a window
 *
 * A claim stores the next offset before its send.
 *
 * @param[in] w     the window, under the ring's lock
 * @param[in] from  the write's first byte
 * @param[in] to    the byte past its last
 * @returns 1 where the window closes
 */
static int reached(const struct afp_window *w, uint64_t from, uint64_t to)
{
    uint64_t length = __atomic_load_n(&w->length, __ATOMIC_ACQUIRE);
    uint64_t next = __atomic_load_n(&w->next, __ATOMIC_RELAXED);
    return next >= length
           || (from < next
               && to > __atomic_load_n(&w->start, __ATOMIC_RELAXED));
}

/*!
 * @brief Close the windows of a file that a data fork's change reaches
 *
 * @param[in] server  the file's server
 * @param[in] cnid    its node ID, or 0: every window closes
 * @param[in] at      the change's first byte
 * @param[in] len     its bytes, or 0 if unknown: all the file's windows close
 * @param[in] size    the fork's recorded length
 */
void ahead_changed(struct afp_server *server, uint32_t cnid, uint64_t at,
                   uint64_t len, uint64_t size)
{
    uint64_t closed[AFP_WINDOW_SET_WORDS] = { 0 };

    /* An Apple server shows a sibling's writes at the writer's FPFlushFork
     * alone: there every window of the file closes. */
    if (len > 0 && cnid != 0 && !afp_server_is_apple(server)) {
        rings_close_written(server, cnid, at, at + len, size, reached,
                            closed);
    } else {
        rings_close_file(server, cnid, NULL, cnid ? size : 0, closed);
    }

    rings_queue_closed(server, closed);
}

/*!
 * @brief Take a window's stamp as its fork's, a closer's values with it
 *
 * A missed raise of an open window's stamp reopens it shorter.
 *
 * @param[in,out] fp  the fork, under its read-ahead lock
 * @param[in]     w   the window, its gate loaded with acquire
 */
static void take_stamp(struct afp_file_info *fp, const struct afp_window *w)
{
    fp->stamp.mod_ns = __atomic_load_n(&w->stamp.mod_ns, __ATOMIC_RELAXED);
    fp->stamp.size = __atomic_load_n(&w->stamp.size, __ATOMIC_RELAXED);
    fp->stamped = 1;
}

/*!
 * @brief Detach a fork's window, closing it and taking its stamp
 *
 * The run ends with its window: a reopening asks the opening's reach.
 *
 * @param[in,out] fp  the fork, under its read-ahead lock
 * @param[in,out] g   the giver
 */
static void detach(struct afp_file_info *fp, struct giving *g)
{
    struct afp_window *w = fp->window;

    if (!w) {
        return;
    }

    fp->window = NULL;
    fp->run_next = 0;
    pthread_mutex_lock(&w->lock);

    if (rings_window_open(w)) {
        rings_close(w, NULL, 0);
    }

    take_stamp(fp, w);
    let_go(w, g, drop(w, g));
}

/*!
 * @brief Open a window for a fork's read, holding the fork's reference on it
 *
 * @param[in]     volume   volume of the fork
 * @param[in,out] fp       the fork, under its read-ahead lock
 * @param[in]     at       the read's first byte
 * @param[in]     size     its bytes
 * @param[in]     before   the bytes read in a row before it
 * @param[in]     run_end  the run's reach past the read
 * @param[in,out] g        the giver
 * @returns the window, open and under its lock, or NULL where none opens
 */
static struct afp_window *open_window(struct afp_volume *volume,
                                      struct afp_file_info *fp, uint64_t at,
                                      uint64_t size, uint64_t before,
                                      uint64_t run_end, struct giving *g)
{
    const struct afp_server *server = volume->server;
    struct opening o = {
        .at = at,
        .size = size,
        .before = before,
        .whole = (uint64_t) volume->prefetch
                 * __atomic_load_n(&server->quantum, __ATOMIC_RELAXED),
        .apple = afp_server_is_apple(server),
    };
    struct afp_stamp stamp;
    struct afp_window *w;

    if ((size < AHEAD_MIN_RUN && before < AHEAD_MIN_RUN && at != 0)
            || rings_windows_taken(server) >= AFP_RING_ENTRIES
            || (o.apple && __atomic_load_n(&fp->writer_gate, __ATOMIC_ACQUIRE))
            || afp_server_writes_through(server)) {
        return NULL;
    }

    afpc_point(AFPC_POINT_AHEAD_OPEN, fp);
    w = dir_cache_open_window(volume, fp, fp->stamped ? &fp->stamp : NULL,
                              __atomic_load_n(&fp->size, __ATOMIC_RELAXED),
                              opens, &o, &stamp);

    if (!w) {
        return NULL;
    }

    afpc_point(AFPC_POINT_AHEAD_SETUP, w);
    pthread_mutex_lock(&w->lock);
    w->refs = 1;
    w->readahead = volume->readahead;
    w->first = 0;
    __atomic_store_n(&w->start, at, __ATOMIC_RELAXED);
    __atomic_store_n(&w->next, at, __ATOMIC_RELAXED);
    /* After the offsets, which a write's closer loads after it. */
    __atomic_store_n(&w->length, stamp.size, __ATOMIC_RELEASE);
    w->least = at + (stamp.size <= o.whole ? o.whole : 4 * o.whole);
    w->reach = w->least > run_end ? w->least : run_end;

    /* A scan closed it after its take: no close is undone, and the values
     * it wrote are the fork's. */
    if (!rings_window_open(w)) {
        take_stamp(fp, w);
        let_go(w, g, drop(w, g));
        return NULL;
    }

    fp->stamp = stamp;
    fp->stamped = 1;
    fp->window = w;
    return w;
}

/*!
 * @brief Take a read from a fork's open window up to its bytes, the read's
 *        reference held
 *
 * The places from the next offset through the read's last are sent before any
 * wait: the kernel may deliver the reads before it out of order.
 *
 * @param[in,out] w       the window, under its lock, which this lets go
 * @param[in]     opened  1 where this read opened the window
 * @param[out]    closed  receives AHEAD_ELSEWHERE where the first test refuses
 *                        the read, or AHEAD_RUN_ENDS where its replies close it
 * @param[in,out] g       the giver, with any quanta of a window the read
 *                        detached
 * @param[in,out] t       the take, its read's at, size and run_end set,
 *                        which receives its places and pieces
 * @returns 0 with the read's pieces, none at the end, AHEAD_AS_ASKED, or
 *          -EIO where a place timed out
 */
static int take_read(struct afp_window *w, int opened, int *closed,
                     struct giving *g, struct ahead_take *t)
{
    const uint64_t q = w->quantum;
    const uint64_t at = t->at;
    const uint64_t size = t->size;
    const uint64_t places_end = w->start + (uint64_t) w->readahead * q;
    struct dsi_post *const window_post = &w->post;
    struct afp_place **const mine = t->mine;
    struct afp_place *claimed[AFP_SPARES];
    int results[AFP_SPARES] = { 0 };
    unsigned int count;
    unsigned int nclaimed = 0;
    unsigned int upto;
    uint64_t lo;
    uint64_t hi;
    uint64_t k0;
    uint64_t end;
    uint64_t done;
    int post;
    int timed_out = 0;
    int refused = 0;
    int ret = AHEAD_AS_ASKED;

    if (!rings_window_open(w) || at < w->start
            || at > (w->reach > w->next ? w->reach : w->next)
            || at >= places_end
            || (at + size > places_end && places_end <= w->length)) {
        rings_close(w, NULL, 0);
        *closed = AHEAD_ELSEWHERE;
        let_go(w, g, drop(w, g));
        return AHEAD_AS_ASKED;
    }

    lo = at < w->length ? at : w->length;
    hi = at + size < w->length + 1 ? at + size : w->length + 1;
    k0 = (lo - w->start) / q;
    count = (unsigned int)((hi - 1 - w->start) / q - k0 + 1);

    for (uint64_t used = places_used(w); used < k0 + count; used++) {
        claimed[nclaimed++] = claim(w, place_at(w, used),
                                    w->start + used * q);
    }

    for (unsigned int i = 0; i < count; i++) {
        mine[i] = place_at(w, k0 + i);
        mine[i]->readers++;
    }

    for (unsigned int i = 0; i < nclaimed; i++) {
        int rc = AFP_NEVER_LEFT;
        /* A window closed since its claims sends no more of them: none waits
         * for a ring place that fill_slot() would refuse. */
        refused |= !rings_window_open(w);
        let_go(w, g, 0);
        unmap(g);

        if (!refused) {
            rc = send_place(w, claimed[i], DSI_SEND_NO_RECONNECT);
        }

        pthread_mutex_lock(&w->lock);
        end_claim(w, claimed[i], rc, g);
        refused |= rc != 0;
    }

    /* Its own quantum first on the wire, the opening's reach beside it. */
    post = opened && !refused && wants_asks(w);

    for (unsigned int i = 0; i < count && !refused; i++) {
        struct afp_place *p = mine[i];

        while (p->state != AFP_PLACE_ASKED && !refused) {
            int rc;

            if (p->state == AFP_PLACE_CLAIMED) {
                afpc_point(AFPC_POINT_AHEAD_WAIT, w);
                pthread_cond_wait(&w->claims, &w->lock);
                continue;
            }

            if (!rings_window_open(w)) {
                refused = 1;
                break;
            }

            claim(w, p, p->at);
            pthread_mutex_unlock(&w->lock);
            rc = send_place(w, p, DSI_SEND_NO_RECONNECT);
            pthread_mutex_lock(&w->lock);
            end_claim(w, p, rc, g);
            refused = rc != 0;
        }

        if (!refused) {
            let_go(w, g, 0);
            unmap(g);

            if (post) {
                afpc_dsi_post_queue(w->server, &window_post, 1);
                post = 0;
            }

            results[i] = afp_call_wait(&p->call);
            pthread_mutex_lock(&w->lock);
            timed_out |= results[i] == ETIMEDOUT;
        }
    }

    upto = count;

    for (unsigned int i = 0; i < count && !refused; i++) {
        /* An end below the window's length is the server's to say: a write
         * past the asked bytes, which keeps the window, can move it. */
        if (results[i] == kFPEOFErr
                && mine[i]->at + mine[i]->rx.size >= w->length) {
            upto = i + 1;
            break;
        }

        /* A short reply before the file's end: the window can say nothing. */
        if (results[i] != kFPNoErr || mine[i]->rx.size < mine[i]->len) {
            refused = 2;
        }
    }

    /* No end seen and the read runs past the stamp: the server answers it. */
    if (!refused && results[upto - 1] != kFPEOFErr && at + size > w->length) {
        refused = 2;
    }

    /* A place the expiry failed fails the read, whatever came after it. */
    if (refused && timed_out) {
        ret = -EIO;
        refused = 2;
    }

    if (refused == 2) {
        rings_close(w, NULL, 0);
        *closed = AHEAD_RUN_ENDS;
    }

    if (refused) {
        for (unsigned int i = 0; i < count; i++) {
            mine[i]->readers--;
        }

        let_go(w, g, drop(w, g));
        return ret;
    }

    let_go(w, g, 0);
    unmap(g);
    afpc_point(AFPC_POINT_AHEAD_TAKEN, w);
    end = mine[upto - 1]->at + mine[upto - 1]->rx.size;
    done = at < end ? (at + size < end ? at + size : end) - at : 0;
    t->count = count;
    t->upto = upto;
    t->eof = results[upto - 1] == kFPEOFErr && at + size >= end;
    t->npieces = 0;

    for (unsigned int i = 0; i < upto; i++) {
        const struct afp_place *p = mine[i];
        t->from[i] = at > p->at ? at : p->at;
        t->to[i] = at + done < p->at + p->rx.size ? at + done
                   : p->at + p->rx.size;

        if (t->from[i] < t->to[i]) {
            t->pieces[t->npieces].iov_base = p->rx.data
                                             + (t->from[i] - p->at);
            t->pieces[t->npieces].iov_len = (size_t)(t->to[i] - t->from[i]);
            t->npieces++;
        }
    }

    return 0;
}

/*!
 * @brief Release a read the window answered, sliding the window past it
 *
 * @param[in]     t       the take
 * @param[out]    closed  receives AHEAD_RUN_ENDS where the read closed the
 *                        window
 * @param[in,out] g       the giver
 */
static void release_window(const struct ahead_take *t, int *closed,
                           struct giving *g)
{
    struct afp_window *w = t->w;
    const uint64_t q = w->quantum;
    struct dsi_post *const window_post = &w->post;
    int post;
    pthread_mutex_lock(&w->lock);
    /* Before this read's growth: its replies' quanta go out at the next read,
     * and a window reopened at a read asks the opening's alone. */
    w->reach = w->least > t->run_end ? w->least : t->run_end;

    for (unsigned int i = 0; i < t->upto; i++) {
        struct afp_place *p = t->mine[i];

        if (t->from[i] < t->to[i]) {
            p->given += t->to[i] - t->from[i];

            if (t->to[i] - p->at > p->furthest) {
                p->furthest = t->to[i] - p->at;
            }
        }

        if (!p->read) {
            p->read = 1;
            w->least += 2 * q;
        }
    }

    if (t->eof) {
        rings_close(w, NULL, 0);
        *closed = AHEAD_RUN_ENDS;
    }

    for (unsigned int i = 0; i < t->count; i++) {
        t->mine[i]->readers--;
    }

    slide(w, g);

    if (rings_window_open(w) && w->start == w->next && w->next >= w->length) {
        rings_close(w, NULL, 0);
        *closed = AHEAD_RUN_ENDS;
    }

    post = wants_asks(w);
    let_go(w, g, drop(w, g));

    /* Queued unlocked: the act the post wakes takes the window's lock. */
    if (post) {
        afpc_dsi_post_queue(w->server, &window_post, 1);
    }
}

/*!
 * @brief Detach the window a read closed from its fork, where no reader has
 *        opened again in the entry meanwhile
 *
 * @param[in] t       the read's take
 * @param[in] closed  AHEAD_ELSEWHERE, where the run goes on from the read,
 *                    or AHEAD_RUN_ENDS
 */
static void detach_closed(const struct ahead_take *t, int closed)
{
    struct afp_file_info *fp = t->fp;
    struct giving g = { .count = 0 };
    afpc_point(AFPC_POINT_AHEAD_DETACH, fp);
    pthread_mutex_lock(&fp->ahead_lock);

    if (fp->window == t->w && !rings_window_open(t->w)) {
        detach(fp, &g);

        if (closed == AHEAD_ELSEWHERE) {
            fp->run = t->size;
            fp->run_next = t->at + t->size;
        }
    }

    pthread_mutex_unlock(&fp->ahead_lock);
    unmap(&g);
}

/*!
 * @brief Take a data fork's read from its window, opening one where its run
 *        and the file's stamp allow
 *
 * A read the window answers holds its places and the window until
 * ahead_release(); every other answer ends the read here.
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     size    the read's bytes
 * @param[in]     offset  byte offset to read from
 * @param[in,out] fp      the open fork, which may read ahead
 * @param[out]    t       the take, the caller's
 * @returns 0 with the read's pieces in t, none at the end, AHEAD_AS_ASKED,
 *          or -EIO where a place of the window timed out
 */
int ahead_take(struct afp_volume *volume, size_t size, off_t offset,
               struct afp_file_info *fp, struct ahead_take *t)
{
    struct giving g = { .count = 0 };
    struct afp_window *w;
    uint64_t at = (uint64_t) offset;
    uint64_t before;
    uint64_t run_end;
    int opened = 0;
    int closed = 0;
    int ret;

    if (size == 0 || offset < 0) {
        return AHEAD_AS_ASKED;
    }

    pthread_mutex_lock(&fp->ahead_lock);

    /* The forget's gate: a fork it took fails as asked. */
    if (__atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE) == 0) {
        detach(fp, &g);
        pthread_mutex_unlock(&fp->ahead_lock);
        unmap(&g);
        return AHEAD_AS_ASKED;
    }

    if (fp->window && !rings_window_open(fp->window)) {
        detach(fp, &g);
    }

    w = fp->window;
    before = w || (fp->run_next != 0 && at == fp->run_next) ? fp->run : 0;
    fp->run = before + size;
    fp->run_next = w && fp->run_next > at + size ? fp->run_next : at + size;
    run_end = at + fp->run;

    if (w) {
        pthread_mutex_lock(&w->lock);
    } else {
        w = open_window(volume, fp, at, size, before, run_end, &g);
        opened = w != NULL;
    }

    if (!w) {
        pthread_mutex_unlock(&fp->ahead_lock);
        unmap(&g);
        return AHEAD_AS_ASKED;
    }

    w->refs++;
    pthread_mutex_unlock(&fp->ahead_lock); //NOSONAR c:S5489: the window's lock nests in the fork's, and no path takes the fork's under it
    t->fp = fp;
    t->w = w;
    t->at = at;
    t->size = size;
    t->run_end = run_end;
    ret = take_read(w, opened, &closed, &g, t);
    unmap(&g);

    if (closed) {
        detach_closed(t, closed);
    }

    return ret;
}

/*!
 * @brief Release a read ahead_take() answered from the window, once its
 *        answer has its bytes
 *
 * @param[in] t  the take, ended here
 */
void ahead_release(const struct ahead_take *t)
{
    struct giving g = { .count = 0 };
    int closed = 0;
    release_window(t, &closed, &g);
    unmap(&g);

    if (closed) {
        detach_closed(t, closed);
    }
}

/*!
 * @brief Start a fork's run again after a read as asked failed
 *
 * @param[in,out] fp  the fork
 */
void ahead_failed(struct afp_file_info *fp)
{
    pthread_mutex_lock(&fp->ahead_lock);
    fp->run_next = 0;
    pthread_mutex_unlock(&fp->ahead_lock);
}

/*!
 * @brief Close and detach a fork's window, at the fork's release or free
 *
 * No ask of the window leaves after the fork's close.
 *
 * @param[in,out] fp  the fork
 */
void ahead_detach(struct afp_file_info *fp)
{
    struct giving g = { .count = 0 };
    pthread_mutex_lock(&fp->ahead_lock);
    detach(fp, &g);
    pthread_mutex_unlock(&fp->ahead_lock);
    unmap(&g);
}
