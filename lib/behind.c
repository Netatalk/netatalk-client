/*
 *  behind.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief The writes of an open fork that go out before their replies come
 *
 * Part of the low level: an open fork's writes behind.
 * Lane: data.
 * Northbound: the mid level and the session layer.
 * Southbound: the protocol layer and the DSI layer.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "behind.h"
#include "did.h"
#include "dsi.h"
#include "forklist.h"
#include "lowlevel.h"
#include "utils.h"

/* A write that went out and waits for its reply */
struct behind_write {
    struct dsi_request request;
    uint64_t offset;
    uint64_t len;
    /* The fork offset its reply carries, where the server's write ended */
    uint64_t reply;
};

/* Where a fork is on its tender's lists */
enum listing {
    NOT_LISTED,
    /* A request of the fork ended: the tender comes at once */
    LISTED_TO_VISIT,
    /* Its held bytes could not leave: the tender comes at its next pass */
    LISTED_UNSENT,
};

/* An open fork's writes behind */
struct write_behind {
    pthread_mutex_t lock;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    /* The server's tender, which outlives the fork */
    struct write_behind_tender *tender;
    /* The most bytes one write carries: the quantum at the open */
    size_t quantum;
    /* The least bytes a write sends uncopied while another is on its way */
    size_t whole;
    /* len bytes from offset that wait for more or for writes on their way */
    char *held;
    size_t len;
    uint64_t offset;
    /* The end of the bytes held and on their way, 0 without any: the least
     * length the file shows. Read without the lock, as the two below. */
    uint64_t end;
    /* The farthest end its bytes landed at since the file's length was set */
    uint64_t landed_end;
    /* The directory cache's number at the last landing */
    uint64_t landed_at;
    /* The ring sent[]: window long, count on their way, the oldest at first */
    unsigned int window;
    unsigned int first;
    unsigned int count;
    /* The first failure, a positive errno; read without the lock */
    int error;
    /* A write went unanswered: the server, which answers in order, answers
     * none sent after it */
    int unanswered;
    /* The fork's close has begun: nothing leaves the fork any more */
    int ended;
    /* The fork's requests that ended, counted without the lock */
    uint64_t events;
    /* The tender's wakes when the fork's lock was taken */
    uint64_t wakes_seen;
    /* The fork's ended requests then */
    uint64_t events_seen;
    /* The fork's place on the tender's lists. Under the tender's lock, as
     * the three below. */
    struct write_behind *next;
    enum listing listed;
    /* A new session took the fork, until it joins a volume's list again */
    int forgotten;
    /* Counted in the volume's lost_writers, until listed again or freed */
    int counted;
    /* The drains that hold the fork; its free waits for them */
    unsigned int holds;
    struct behind_write sent[];
};

/* A list of forks, in the order they joined */
struct fork_list {
    struct write_behind *head;
    struct write_behind **tail;
};

/* A server's tender: the thread that takes its forks' replies and sends
 * what a fork holds once none of its writes is on its way */
struct write_behind_tender {
    pthread_mutex_t lock;
    /* A wake counted, or the stop */
    pthread_cond_t wake;
    /* The tender let a fork go, or a drain did */
    pthread_cond_t left;
    struct fork_list to_visit;
    struct fork_list unsent;
    /* The wakes so far: a pass answers those before it */
    uint64_t wakes;
    /* The fork the tender is at, or NULL */
    const struct write_behind *at;
    pthread_t thread;
    int stop;
};

/* The forks a drain takes without an allocation */
#define WRITE_BEHIND_DRAIN_FORKS 64

/* send_bytes()'s answer for a request that did not leave */
#define WRITE_BEHIND_UNSENT 1

/* A write of this many bytes or more goes out as it came: Linux hands a
 * mount no more in one call, and joining such writes copies every byte */
#define WRITE_BEHIND_WHOLE (1024U * 1024U)

/* macOS has no O_DIRECT; F_NOCACHE, an fcntl(2), never reaches the daemon */
#ifndef O_DIRECT
#define O_DIRECT 0
#endif

/* FreeBSD and macOS give O_DSYNC a bit of its own */
#ifndef O_DSYNC
#define O_DSYNC 0
#endif

/*!
 * @brief Take a fork off the tender's lists
 *
 * @param[in,out] t   the tender, locked
 * @param[in,out] wb  the fork's writes behind
 */
static void unlist(struct write_behind_tender *t, struct write_behind *wb)
{
    struct fork_list *list = wb->listed == LISTED_UNSENT
                                 ? &t->unsent : &t->to_visit;
    struct write_behind **pp = &list->head;

    if (wb->listed == NOT_LISTED) {
        return;
    }

    while (*pp != wb) {
        pp = &(*pp)->next;
    }

    *pp = wb->next;

    if (list->tail == &wb->next) {
        list->tail = pp;
    }

    wb->next = NULL;
    wb->listed = NOT_LISTED;
}

/*!
 * @brief Put a fork on one of its tender's lists
 *
 * A wake since the lock was taken missed the listing: the tender wakes again.
 *
 * @param[in,out] wb     the fork's writes behind
 * @param[in]     wake   1 for a visit at once, 0 for the next pass
 * @param[in]     wakes  for the next pass, the tender's wakes when the
 *                       fork's lock was taken
 */
static void list_fork(struct write_behind *wb, int wake, uint64_t wakes)
{
    struct write_behind_tender *t = wb->tender;
    struct fork_list *list = wake ? &t->to_visit : &t->unsent;
    pthread_mutex_lock(&t->lock);

    if (!wb->forgotten && wb->listed != LISTED_TO_VISIT
            && (wake || wb->listed == NOT_LISTED)) {
        unlist(t, wb);
        *list->tail = wb;
        list->tail = &wb->next;
        wb->listed = wake ? LISTED_TO_VISIT : LISTED_UNSENT;
    }

    if (wake || t->wakes != wakes) {
        t->wakes++;
        pthread_cond_signal(&t->wake);
    }

    pthread_mutex_unlock(&t->lock);
}

/*!
 * @brief Note the tender's wakes and the fork's ended requests, for let_go()
 *
 * @param[in,out] wb  the fork's writes behind, locked
 */
static void see(struct write_behind *wb)
{
    struct write_behind_tender *t = wb->tender;
    pthread_mutex_lock(&t->lock);
    wb->wakes_seen = t->wakes;
    pthread_mutex_unlock(&t->lock);
    wb->events_seen = __atomic_load_n(&wb->events, __ATOMIC_ACQUIRE);
}

/*!
 * @brief Tell a fork's tender that one of the fork's writes ended
 *
 * The DSI layer calls it under its queue's lock.
 *
 * @param[in,out] context  the fork's writes behind
 */
static void write_ended(void *context)
{
    struct write_behind *wb = context;
    __atomic_add_fetch(&wb->events, 1, __ATOMIC_RELEASE);
    list_fork(wb, 1, 0);
}

/*!
 * @brief Note a fork's landing, once none of its bytes is held or on its way
 *
 * A request numbered before the landing takes the file's length from the note.
 *
 * @param[in,out] wb  the fork's writes behind, locked
 */
static void landed(struct write_behind *wb)
{
    uint64_t end = __atomic_load_n(&wb->end, __ATOMIC_RELAXED);
    uint64_t noted = __atomic_load_n(&wb->landed_end, __ATOMIC_RELAXED);

    if (wb->count != 0 || wb->len != 0) {
        return;
    }

    free(wb->held);
    wb->held = NULL;

    if (end == 0) {
        return;
    }

    /* A reader that finds the end cleared finds the note whole. */
    while (!__atomic_compare_exchange_n(&wb->landed_end, &noted,
                                        max(end, noted), 0, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
        /* A truncation cleared the note in between. */
    }

    __atomic_store_n(&wb->landed_at, dir_cache_changes(wb->volume),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&wb->end, 0, __ATOMIC_RELEASE);
}

/*!
 * @brief Keep what the server answered to a write of the fork
 *
 * A reply short of the bytes is a server out of room that reports no error.
 *
 * @param[in,out] wb      the fork's writes behind, locked
 * @param[in]     rc      the request's result
 * @param[in]     offset  where the write's bytes went
 * @param[in]     len     how many
 * @param[in]     reply   the fork offset the reply carries
 */
static void answered(struct write_behind *wb, int rc, uint64_t offset,
                     uint64_t len, uint64_t reply)
{
    int error = ll_write_errno(rc);
    wb->unanswered = wb->unanswered || afpc_dsi_unanswered(rc);

    if (error == 0 && reply != offset + len) {
        error = reply >= offset && reply < offset + len ? ENOSPC : EIO;
    }

    if (error && wb->error == 0) {
        struct ml_target t;
        __atomic_store_n(&wb->error, error, __ATOMIC_RELEASE);
        fork_names(wb->volume, wb->fp, &t);
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "File '%s': write not acknowledged: %s",
                       t.name, strerror(error));
    }

    wb->fp->dirty = 1;
    ll_fork_changed(wb->volume, wb->fp);
}

/*!
 * @brief Take the reply of the oldest write on its way, and keep its failure
 *
 * @param[in,out] wb  the fork's writes behind, locked, with a write on its way
 */
static void reap(struct write_behind *wb)
{
    struct behind_write *w = &wb->sent[wb->first];
    int rc = wb->unanswered
             ? afpc_dsi_abandon(wb->volume->server, &w->request)
             : afpc_dsi_wait(wb->volume->server, &w->request);
    wb->first = (wb->first + 1) % wb->window;
    wb->count--;
    answered(wb, rc, w->offset, w->len, w->reply);
    landed(wb);

    /* One given up ends with no notice and frees a replay cache place. */
    if (rc == ETIMEDOUT) {
        write_behind_wake(wb->volume->server);
    }
}

/*!
 * @brief Take the replies that have come, with no wait for one
 *
 * @param[in,out] wb  the fork's writes behind, locked
 */
static void reap_ended(struct write_behind *wb)
{
    while (wb->count
            && (wb->unanswered
                || afpc_dsi_ended(&wb->sent[wb->first].request))) {
        reap(wb);
    }
}

/*!
 * @brief Whether bytes can go out without a wait for a reply
 *
 * @param[in] wb      the fork's writes behind, locked
 * @param[in] offset  where the bytes go
 * @param[in] len     how many
 * @returns 1 when they can, 0 otherwise
 */
static int room_for(const struct write_behind *wb, uint64_t offset,
                    size_t len)
{
    if (wb->count >= wb->window) {
        return 0;
    }

    for (unsigned int i = 0; i < wb->count; i++) {
        const struct behind_write *w =
            &wb->sent[(wb->first + i) % wb->window];

        if (w->offset < offset + len && offset < w->offset + w->len) {
            return 0;
        }
    }

    return 1;
}

/*!
 * @brief Send bytes as a request the call waits for
 *
 * The replay cache always has a place for it. Caller holds the fork's lock.
 *
 * @param[in,out] wb      the fork's writes behind, with no write on its way
 * @param[in]     data    the bytes
 * @param[in]     offset  where they go
 * @param[in]     len     how many, the quantum at most
 * @returns 0 once landed, WRITE_BEHIND_UNSENT, or a negative errno
 */
static int send_through(struct write_behind *wb, const char *data,
                        uint64_t offset, size_t len)
{
    uint64_t reply = 0;
    int rc = afp_writeext(wb->volume, fork_number(wb->volume, wb->fp), 0,
                          offset, len, data, &reply);

    if (rc != kFPNoErr && afpc_dsi_fork_unsent()) {
        return WRITE_BEHIND_UNSENT;
    }

    answered(wb, rc, offset, len, reply);
    return -wb->error;
}

/*!
 * @brief Send bytes once the window has room and no write overlaps them
 *
 * @param[in,out] wb      the fork's writes behind, locked
 * @param[in]     data    the bytes, the caller's again once the call returns
 * @param[in]     offset  where they go
 * @param[in]     len     how many, the quantum at most
 * @param[in]     waits   1 for a caller that may wait for a reply, 0 for the
 *                        tender, which sends with no write on its way
 * @returns 0, WRITE_BEHIND_UNSENT, or the fork's failure as a negative errno
 */
static int send_bytes(struct write_behind *wb, const char *data,
                      uint64_t offset, size_t len, int waits)
{
    const struct dsi_notice notice = { write_ended, wb };
    struct behind_write *w;
    int rc;

    for (;;) {
        while (!room_for(wb, offset, len)) {
            reap(wb);
        }

        if (wb->error) {
            return -wb->error;
        }

        /* Fork 0: a failed server-side copy or a new session left no fork. */
        if (__atomic_load_n(&wb->fp->forkid, __ATOMIC_RELAXED) == 0) {
            __atomic_store_n(&wb->error, EIO, __ATOMIC_RELEASE);
            return -EIO;
        }

        w = &wb->sent[(wb->first + wb->count) % wb->window];
        w->offset = offset;
        w->len = len;
        w->reply = 0;
        /* A new session, which reuses fork numbers, refuses the write. */
        rc = afp_writeext_async(wb->volume, &w->request,
                                fork_number(wb->volume, wb->fp), 0, offset,
                                len, data, &w->reply, &notice);

        if (rc == 0) {
            wb->count++;
            return 0;
        }

        if (rc != -EAGAIN || !waits) {
            break;
        }

        /* The server's replay cache has no place for the request. */
        if (wb->count == 0) {
            rc = send_through(wb, data, offset, len);

            if (rc != WRITE_BEHIND_UNSENT) {
                return rc;
            }

            break;
        }

        reap(wb);
    }

    /* The send may have made the new session that took the fork. */
    if (__atomic_load_n(&wb->fp->forkid, __ATOMIC_RELAXED) == 0) {
        __atomic_store_n(&wb->error, EIO, __ATOMIC_RELEASE);
        return -EIO;
    }

    return WRITE_BEHIND_UNSENT;
}

/*!
 * @brief Send the held bytes
 *
 * @param[in,out] wb     the fork's writes behind, locked, with bytes held
 * @param[in]     waits  1 for a caller that may wait for a reply, 0 for the
 *                       tender
 * @returns what send_bytes() returns
 */
static int send_held(struct write_behind *wb, int waits)
{
    int ret = send_bytes(wb, wb->held, wb->offset, wb->len, waits);

    if (ret != 0) {
        return ret;
    }

    wb->len = 0;
    return 0;
}

/*!
 * @brief Copy bytes after the held ones
 *
 * @param[in,out] wb    the fork's writes behind, locked
 * @param[in]     data  the bytes
 * @param[in]     len   how many, within the quantum's rest
 * @returns 0, or -ENOMEM
 */
static int hold(struct write_behind *wb, const char *data, size_t len)
{
    if (!wb->held && (wb->held = malloc(wb->quantum)) == NULL) {
        return -ENOMEM;
    }

    memcpy(wb->held + wb->len, data, len);
    wb->len += len;
    return 0;
}

/*!
 * @brief Let a fork's lock go, and leave what waits to the tender
 *
 * A reply while the lock was held brings the tender again: it found it taken.
 *
 * @param[in,out] wb  the fork's writes behind, locked
 */
static void let_go(struct write_behind *wb)
{
    int unsent = wb->len != 0 && wb->count == 0 && wb->error == 0;
    int on_their_way = wb->count != 0;
    uint64_t wakes = wb->wakes_seen;
    uint64_t seen = wb->events_seen;
    pthread_mutex_unlock(&wb->lock);

    if (unsent) {
        list_fork(wb, 0, wakes);
    } else if (on_their_way
               && __atomic_load_n(&wb->events, __ATOMIC_ACQUIRE) != seen) {
        list_fork(wb, 1, 0);
    }
}

/*!
 * @brief Take a fork's lock for a look at its writes
 *
 * @param[in,out] wb  the fork's writes behind
 */
static void take(struct write_behind *wb)
{
    pthread_mutex_lock(&wb->lock);
    see(wb);
}

/*!
 * @brief Take a fork's replies that came and send what it holds, with no wait
 *
 * @param[in,out] wb  the fork's writes behind
 */
static void visit(struct write_behind *wb)
{
    if (pthread_mutex_trylock(&wb->lock) != 0) {
        return;
    }

    see(wb);
    reap_ended(wb);

    if (wb->len && wb->count == 0 && wb->error == 0
            && afp_server_room(wb->volume->server) != AFP_ROOM_AWAITED) {
        send_held(wb, 0);
    }

    let_go(wb);
}

/*!
 * @brief Visit the forks listed, pass by pass, until the server goes
 *
 * No visit waits for a reply or for a fork's lock.
 *
 * @param[in,out] arg  the tender
 * @returns NULL
 */
static void *tend(void *arg)
{
    struct write_behind_tender *t = arg;
    uint64_t answered_wakes = 0;
    afpc_dsi_start_no_reconnect();
    pthread_mutex_lock(&t->lock);

    while (!t->stop) {
        struct write_behind *wb;

        if (t->wakes == answered_wakes) {
            pthread_cond_wait(&t->wake, &t->lock);
            continue;
        }

        answered_wakes = t->wakes;

        for (wb = t->unsent.head; wb; wb = wb->next) {
            wb->listed = LISTED_TO_VISIT;
        }

        *t->to_visit.tail = t->unsent.head;

        if (t->unsent.head) {
            t->to_visit.tail = t->unsent.tail;
        }

        t->unsent.head = NULL;
        t->unsent.tail = &t->unsent.head;

        while ((wb = t->to_visit.head) != NULL && !t->stop) {
            unlist(t, wb);
            t->at = wb;
            pthread_mutex_unlock(&t->lock);
            visit(wb);
            pthread_mutex_lock(&t->lock);
            t->at = NULL;
            pthread_cond_broadcast(&t->left);
        }
    }

    pthread_mutex_unlock(&t->lock);
    return NULL;
}

/*!
 * @brief Find a server's tender, made for its first fork that writes behind
 *
 * @param[in,out] server  the server
 * @returns the tender, or NULL when it cannot be made
 */
static struct write_behind_tender *tender_of(struct afp_server *server)
{
    static pthread_mutex_t making = PTHREAD_MUTEX_INITIALIZER;
    struct write_behind_tender *t =
        __atomic_load_n(&server->tender, __ATOMIC_ACQUIRE);

    if (t) {
        return t;
    }

    pthread_mutex_lock(&making);
    t = server->tender;

    if (t == NULL && (t = calloc(1, sizeof(*t))) != NULL) {
        pthread_mutex_init(&t->lock, NULL);
        pthread_cond_init(&t->wake, NULL);
        pthread_cond_init(&t->left, NULL);
        t->to_visit.tail = &t->to_visit.head;
        t->unsent.tail = &t->unsent.head;

        if (pthread_create(&t->thread, NULL, tend, t) == 0) {
            __atomic_store_n(&server->tender, t, __ATOMIC_RELEASE);
        } else {
            pthread_cond_destroy(&t->left);
            pthread_cond_destroy(&t->wake);
            pthread_mutex_destroy(&t->lock);
            free(t);
            t = NULL;
        }
    }

    pthread_mutex_unlock(&making);
    return t;
}

/*!
 * @brief Have a server's tender pass its forks once more
 *
 * @param[in,out] server  the server
 */
void write_behind_wake(struct afp_server *server)
{
    struct write_behind_tender *t =
        __atomic_load_n(&server->tender, __ATOMIC_ACQUIRE);

    if (t == NULL) {
        return;
    }

    pthread_mutex_lock(&t->lock);
    t->wakes++;
    pthread_cond_signal(&t->wake);
    pthread_mutex_unlock(&t->lock);
}

/*!
 * @brief End a server's tender, as the server is freed
 *
 * @param[in,out] server  the server, with no fork left
 */
void write_behind_stop(struct afp_server *server)
{
    struct write_behind_tender *t = server->tender;

    if (t == NULL) {
        return;
    }

    pthread_mutex_lock(&t->lock);
    t->stop = 1;
    pthread_cond_signal(&t->wake);
    pthread_mutex_unlock(&t->lock);
    pthread_join(t->thread, NULL);
    pthread_cond_destroy(&t->left);
    pthread_cond_destroy(&t->wake);
    pthread_mutex_destroy(&t->lock);
    free(t);
    server->tender = NULL;
}

/*!
 * @brief Let go of held bytes that cannot leave
 *
 * @param[in,out] wb  the fork's writes behind, locked, with no write on its way
 */
static void lose_held(struct write_behind *wb)
{
    wb->len = 0;
    free(wb->held);
    wb->held = NULL;
    __atomic_store_n(&wb->end, 0, __ATOMIC_RELEASE);
}

/*!
 * @brief Send the held bytes and wait for every write on its way
 *
 * @param[in,out] wb  the fork's writes behind, locked
 * @returns 0, or 1 while bytes that did not leave stay held
 */
static int drain(struct write_behind *wb)
{
    /* A failure that has come keeps the held bytes from leaving. */
    reap_ended(wb);

    if (wb->len) {
        send_held(wb, 1);
    }

    while (wb->count) {
        reap(wb);
    }

    if (wb->len && wb->error) {
        lose_held(wb);
    }

    landed(wb);
    return wb->len != 0;
}

/*!
 * @brief Let an open fork write behind
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the open fork
 * @param[in]     flags   the open's flags
 */
void write_behind_start(struct afp_volume *volume, struct afp_file_info *fp,
                        int flags)
{
    struct write_behind_tender *t;
    struct write_behind *wb;

    if (fp->resource || !fp->writable || fp->sync
            || (flags & (O_DIRECT | O_DSYNC))
            || volume->writebehind < 1 || volume->server->quantum == 0
            || volume->server->using_version->av_number < 30
            || !(volume->extra_flags & VOLUME_EXTRA_FLAGS_NO_LOCKING)
            || (t = tender_of(volume->server)) == NULL
            || (wb = calloc(1, sizeof(*wb) + volume->writebehind
                            * sizeof(wb->sent[0]))) == NULL) {
        return;
    }

    pthread_mutex_init(&wb->lock, NULL);
    wb->window = volume->writebehind;
    wb->volume = volume;
    wb->fp = fp;
    wb->tender = t;
    wb->quantum = volume->server->quantum;
    wb->whole = min(wb->quantum, (size_t) WRITE_BEHIND_WHOLE);
    /* The fork is on the volume's list, whose walkers read the record. */
    pthread_mutex_lock(&volume->open_forks_mutex);
    fp->behind = wb;
    pthread_mutex_unlock(&volume->open_forks_mutex);
}

/*!
 * @brief Write to a fork that writes behind
 *
 * @param[in,out] fp      the open fork, which writes behind
 * @param[in]     data    the bytes, the caller's again once the call returns
 * @param[in]     size    bytes to write
 * @param[in]     offset  byte offset to write at
 * @returns size, WRITE_BEHIND_THROUGH, or a negative errno
 */
int write_behind(struct afp_file_info *fp, const char *data, size_t size,
                 off_t offset)
{
    struct write_behind *wb = fp->behind;
    uint64_t at = (uint64_t) offset;
    uint64_t end;
    size_t done = 0;
    size_t part;
    int refused = 0;
    int ret = 0;
    afpc_dsi_mark();
    take(wb);
    reap_ended(wb);

    if (wb->error) {
        ret = -wb->error;
        goto out;
    }

    if (wb->ended || __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED) == 0) {
        ret = -EIO;
        goto out;
    }

    /* A suspend sets the mark, then sends what each fork holds: the write is
     * its caller's to send, unless its call waited out the server. */
    if (afp_server_is_suspended(wb->volume->server)) {
        ret = afpc_dsi_waited_out(wb->volume->server)
              ? -EIO : WRITE_BEHIND_THROUGH;
        goto out;
    }

    if (wb->len && at != wb->offset + wb->len) {
        ret = send_held(wb, 1);
    }

    end = __atomic_load_n(&wb->end, __ATOMIC_RELAXED);

    while (ret == 0 && done < size) {
        if (wb->len == wb->quantum && (ret = send_held(wb, 1)) != 0) {
            /* The write fails: its held bytes and its end are undone. */
            if (ret == WRITE_BEHIND_UNSENT && done) {
                wb->len -= done;
                __atomic_store_n(&wb->end, end, __ATOMIC_RELEASE);
            }

            break;
        }

        if (wb->len == 0) {
            wb->offset = at + done;
        }

        part = min(size - done, wb->quantum - wb->len);
        ret = wb->len == 0 && (part >= wb->whole || wb->count == 0)
              ? send_bytes(wb, data + done, at + done, part, 1)
              : hold(wb, data + done, part);

        if (ret == WRITE_BEHIND_UNSENT && part < wb->whole) {
            ret = hold(wb, data + done, part);
            refused = 1;
        }

        if (ret == 0) {
            done += part;
        }

        /* Before the next send, as a new session made meanwhile reads it. */
        if (done && at + done > __atomic_load_n(&wb->end, __ATOMIC_RELAXED)) {
            __atomic_store_n(&wb->end, at + done, __ATOMIC_RELEASE);
        }
    }

    /* With no write on its way, nothing else sends what the fork holds. */
    if (ret == 0 && !refused && wb->len
            && (wb->len == wb->quantum || wb->count == 0)
            && send_held(wb, 1) < 0) {
        ret = -wb->error;
    }

    /* What send_through() sent has landed, with no reply to reap. */
    landed(wb);
out:
    let_go(wb);
    afpc_dsi_unmark();

    if (ret == WRITE_BEHIND_UNSENT) {
        return -EIO;
    }

    return ret ? ret : (int) size;
}

/*!
 * @brief Send a fork's held bytes and wait for its writes on their way
 *
 * @param[in,out] fp  the open fork
 * @returns 0, the fork's first failure as a negative errno, or -EIO while
 *          bytes stay held or the call waited out the server
 */
int write_behind_drain(struct afp_file_info *fp)
{
    struct write_behind *wb = fp->behind;
    int ret;

    if (!wb) {
        return 0;
    }

    afpc_dsi_mark();
    take(wb);
    ret = drain(wb) || afpc_dsi_waited_out(wb->volume->server) ? -EIO : 0;

    if (wb->error) {
        ret = -wb->error;
    }

    let_go(wb);
    afpc_dsi_unmark();
    return ret;
}

/*!
 * @brief Hold the write-behinds a drain is to take
 *
 * @param[in]     volume  volume of the forks
 * @param[in]     fp      an open fork of the file, or NULL
 * @param[in]     did     without fp, the file's directory
 * @param[in]     name    without fp, the file's name in the UNIX form, or
 *                        NULL for every fork of the volume
 * @param[in,out] out     the caller's room, or receives memory to free for more
 * @param[in]     room    capacity of the caller's room
 * @returns how many are held, or -ENOMEM
 */
static int forks_to_drain(struct afp_volume *volume,
                          const struct afp_file_info *fp, unsigned int did,
                          const char *name, struct write_behind ***out,
                          unsigned int room)
{
    unsigned int cnid = 0;
    unsigned int found;
    unsigned int n = 0;
    /* A volume's drain takes a fork whose writer has yet to tell its end. */
    int every = fp == NULL && name == NULL;
    pthread_mutex_lock(&volume->open_forks_mutex);
    /* Only a fork open for writing writes behind. */
    found = __atomic_load_n(&volume->writable_forks, __ATOMIC_RELAXED);

    /* A rename rewrites a fork's names under the list's lock. */
    if (fp) {
        did = fp->did;
        name = fp->name;
        cnid = fp->cnid;
    }

    if (found > room && (*out = malloc(found * sizeof(**out))) == NULL) {
        pthread_mutex_unlock(&volume->open_forks_mutex);
        return -ENOMEM;
    }

    for (const struct afp_file_info *p = volume->open_forks;
            p && n < max(found, room); p = p->largelist_next) {
        struct write_behind *wb = p->behind;

        if (wb && (every || (__atomic_load_n(&wb->end, __ATOMIC_RELAXED) != 0
                             && fork_named(p, did, name, cnid)))) {
            pthread_mutex_lock(&wb->tender->lock);
            wb->holds++;
            pthread_mutex_unlock(&wb->tender->lock);
            (*out)[n++] = wb;
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return (int) n;
}

/*!
 * @brief Drain the write-behinds that forks_to_drain() holds
 *
 * Each fork is drained once, however its writers go on.
 *
 * @param[in]  volume  volume of the forks
 * @param[in]  fp      an open fork of the file, or NULL
 * @param[in]  did     without fp, the file's directory
 * @param[in]  name    without fp, the file's name in the UNIX form, or NULL
 *                     for every fork of the volume
 * @param[out] silent  receives whether the call waited out the server, or
 *                     NULL for no mark
 * @returns 0, -EIO while a fork's bytes stay held, or -ENOMEM
 */
static int drain_forks(struct afp_volume *volume,
                       const struct afp_file_info *fp, unsigned int did,
                       const char *name, int *silent)
{
    struct write_behind *few[WRITE_BEHIND_DRAIN_FORKS];
    struct write_behind **wbs = few;
    int held = 0;
    int n;

    if (__atomic_load_n(&volume->writable_forks, __ATOMIC_RELAXED) == 0) {
        return 0;
    }

    if (silent != NULL) {
        afpc_dsi_mark();
    }

    n = forks_to_drain(volume, fp, did, name, &wbs, WRITE_BEHIND_DRAIN_FORKS);

    for (int i = 0; i < n; i++) {
        take(wbs[i]);
        held |= drain(wbs[i]);
        let_go(wbs[i]);
    }

    if (silent != NULL) {
        *silent = afpc_dsi_waited_out(volume->server);
        afpc_dsi_unmark();
    }

    /* A volume's forks have one server, and its tender. */
    if (n > 0) {
        pthread_mutex_lock(&wbs[0]->tender->lock);

        for (int i = 0; i < n; i++) {
            wbs[i]->holds--;
        }

        pthread_cond_broadcast(&wbs[0]->tender->left);
        pthread_mutex_unlock(&wbs[0]->tender->lock);
    }

    if (wbs != few) {
        free(wbs);
    }

    return n < 0 ? n : held ? -EIO : 0;
}

/*!
 * @brief Drain a file's forks ahead of a request that must follow them
 *
 * @param[in] volume  volume of the forks
 * @param[in] fp      an open fork of the file, or NULL
 * @param[in] did     without fp, the file's directory
 * @param[in] name    without fp, the file's name in the UNIX form
 * @returns drain_forks()'s result, or -EIO where the call waited out the server
 */
static int drain_ahead(struct afp_volume *volume,
                       const struct afp_file_info *fp, unsigned int did,
                       const char *name)
{
    int silent = 0;
    int ret = drain_forks(volume, fp, did, name, &silent);
    return ret == 0 && silent ? -EIO : ret;
}

/*!
 * @brief Drain a file's forks ahead of a request that reads or changes it
 *
 * @param[in] volume  volume of the file
 * @param[in] fp      an open fork of the file, or a pseudo-file's record
 * @returns 0, -EIO while bytes stay held or the call waited out the server,
 *          or -ENOMEM
 */
int write_behind_drain_file(struct afp_volume *volume,
                            const struct afp_file_info *fp)
{
    return drain_ahead(volume, fp, 0, NULL);
}

/*!
 * @brief Forget how far a file's forks landed, as the mount sets its length
 *
 * @param[in] volume  volume of the file
 * @param[in] fp      an open fork of the file
 */
void write_behind_cut(struct afp_volume *volume,
                      const struct afp_file_info *fp)
{
    if (__atomic_load_n(&volume->writable_forks, __ATOMIC_RELAXED) == 0) {
        return;
    }

    pthread_mutex_lock(&volume->open_forks_mutex);

    for (const struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (p->behind && fork_named(p, fp->did, fp->name, fp->cnid)) {
            __atomic_store_n(&p->behind->landed_end, 0, __ATOMIC_RELEASE);
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
}

/*!
 * @brief Drain the file at a name ahead of a request that changes it
 *
 * @param[in] volume  volume of the file
 * @param[in] did     its directory
 * @param[in] name    its name, in the UNIX form
 * @returns 0, or a negative errno, as write_behind_drain_file() gives it
 */
int write_behind_drain_named(struct afp_volume *volume, unsigned int did,
                             const char *name)
{
    return drain_ahead(volume, NULL, did, name);
}

/*!
 * @brief Drain the file at a name ahead of a request that shows it
 *
 * Bytes still held fail no such request: they show in what the caller reads.
 *
 * @param[in] volume  volume of the file
 * @param[in] did     its directory
 * @param[in] name    its name, in the UNIX form
 * @returns 0, -EIO where the call waited out the server, or -ENOMEM
 */
int write_behind_drain_shown(struct afp_volume *volume, unsigned int did,
                             const char *name)
{
    int silent = 0;
    int ret = drain_forks(volume, NULL, did, name, &silent);
    return silent ? -EIO : ret == -ENOMEM ? ret : 0;
}

/*!
 * @brief Send the held bytes of a volume's forks and wait for their writes
 *
 * @param[in] volume  the volume
 * @returns 0, -EIO while bytes stay held, or -ENOMEM
 */
int write_behind_drain_volume(struct afp_volume *volume)
{
    return drain_forks(volume, NULL, 0, NULL, NULL);
}

/*!
 * @brief Show the length a file's writes behind reach in its parameters
 *
 * @param[in]     volume  volume of the file
 * @param[in]     did     its directory
 * @param[in]     name    its name, in the UNIX form
 * @param[in]     sent    dir_cache_changes() before the parameters' request
 * @param[in,out] e       the file's parameters
 * @returns 1 when a fork of the file that has not failed writes behind,
 *          0 otherwise
 */
int write_behind_merge(struct afp_volume *volume, unsigned int did,
                       const char *name, uint64_t sent,
                       struct afp_dirent *e)
{
    unsigned int cnid = (e->valid & kFPNodeIDBit) ? e->cnid : 0;
    uint64_t end;
    int found = 0;

    if (__atomic_load_n(&volume->writable_forks, __ATOMIC_RELAXED) == 0
            || e->isdir) {
        return 0;
    }

    pthread_mutex_lock(&volume->open_forks_mutex);

    for (const struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (p->behind && fork_named(p, did, name, cnid)
                && __atomic_load_n(&p->behind->error, __ATOMIC_ACQUIRE) == 0) {
            found = 1;
            end = __atomic_load_n(&p->behind->end, __ATOMIC_ACQUIRE);

            /* The reply may predate bytes that landed after it was sent. */
            if (__atomic_load_n(&p->behind->landed_at, __ATOMIC_ACQUIRE)
                    > sent) {
                uint64_t note = __atomic_load_n(&p->behind->landed_end,
                                                __ATOMIC_RELAXED);
                end = max(end, note);
            }

            if (end > e->size) {
                e->size = end;
            }
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return found;
}

/*!
 * @brief Count a volume's open files with unacknowledged bytes
 *
 * @param[in,out] volume  the volume
 * @returns how many of its listed forks have failed
 */
int write_behind_failures(struct afp_volume *volume)
{
    int failed = 0;

    if (__atomic_load_n(&volume->writable_forks, __ATOMIC_RELAXED) == 0) {
        return 0;
    }

    pthread_mutex_lock(&volume->open_forks_mutex);

    for (const struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        failed += p->behind
                  && __atomic_load_n(&p->behind->error, __ATOMIC_ACQUIRE) != 0;
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return failed;
}

/*!
 * @brief Whether an open fork of a volume has bytes that may still leave
 *
 * @param[in,out] volume  the volume
 * @returns 1 when a listed fork has such bytes, 0 otherwise
 */
int write_behind_pending(struct afp_volume *volume)
{
    int pending = 0;

    if (__atomic_load_n(&volume->writable_forks, __ATOMIC_RELAXED) == 0) {
        return 0;
    }

    pthread_mutex_lock(&volume->open_forks_mutex);

    for (const struct afp_file_info *p = volume->open_forks; p && !pending;
            p = p->largelist_next) {
        pending = p->behind
                  && __atomic_load_n(&p->behind->end, __ATOMIC_ACQUIRE) != 0
                  && __atomic_load_n(&p->behind->error, __ATOMIC_ACQUIRE) == 0;
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return pending;
}

/*!
 * @brief Take a fork that lost its fork number off its tender's lists
 *
 * @param[in,out] fp  the fork's record, under its volume's fork-list lock
 * @returns 1 when the fork loses bytes or had failed, 0 otherwise
 */
int write_behind_forget(struct afp_file_info *fp)
{
    struct write_behind *wb = fp->behind;
    struct write_behind_tender *t;
    int lost;

    if (!wb) {
        return 0;
    }

    t = wb->tender;
    pthread_mutex_lock(&t->lock);
    wb->forgotten = 1;
    unlist(t, wb);
    lost = __atomic_load_n(&wb->end, __ATOMIC_ACQUIRE) != 0
           || __atomic_load_n(&wb->error, __ATOMIC_ACQUIRE) != 0;
    wb->counted = lost;
    pthread_mutex_unlock(&t->lock);
    return lost;
}

/*!
 * @brief Take a fork out of its volume's count of files a new session took
 *
 * @param[in,out] wb  the fork's writes behind, under the tender's lock
 */
static void uncount(struct write_behind *wb)
{
    unsigned int n;

    if (!wb->counted) {
        return;
    }

    wb->counted = 0;
    n = __atomic_load_n(&wb->volume->lost_writers, __ATOMIC_RELAXED);

    /* An unmount may have taken the count already. */
    while (n != 0
            && !__atomic_compare_exchange_n(&wb->volume->lost_writers, &n,
                                            n - 1, 0, __ATOMIC_RELAXED,
                                            __ATOMIC_RELAXED)) {
        /* The failed exchange read the count again. */
    }
}

/*!
 * @brief Give a fork back to its tender, as its record joins a volume's list
 *
 * @param[in,out] fp  the fork's record, under its volume's fork-list lock
 */
void write_behind_listed(struct afp_file_info *fp)
{
    struct write_behind *wb = fp->behind;
    struct write_behind_tender *t;

    if (!wb) {
        return;
    }

    t = wb->tender;
    pthread_mutex_lock(&t->lock);
    wb->forgotten = 0;
    uncount(wb);
    pthread_mutex_unlock(&t->lock);
}

/*!
 * @brief Wait until the tender is at no fork of a volume
 *
 * @param[in] volume  a volume whose forks are off the tender's lists
 */
void write_behind_leave(const struct afp_volume *volume)
{
    struct write_behind_tender *t =
        __atomic_load_n(&volume->server->tender, __ATOMIC_ACQUIRE);

    if (t == NULL) {
        return;
    }

    pthread_mutex_lock(&t->lock);

    while (t->at && t->at->volume == volume) {
        pthread_cond_wait(&t->left, &t->lock);
    }

    pthread_mutex_unlock(&t->lock);
}

/*!
 * @brief End a fork's writes behind, before its close is sent
 *
 * Nothing leaves the fork after it, as its number may go to another file.
 *
 * @param[in,out] fp  the open fork
 * @returns 0, the fork's first failure as a negative errno, or -EIO for
 *          bytes lost
 */
int write_behind_end(struct afp_file_info *fp)
{
    struct write_behind *wb = fp->behind;
    int ret;

    if (!wb) {
        return 0;
    }

    pthread_mutex_lock(&wb->lock);
    ret = drain(wb) ? -EIO : 0;

    if (wb->error) {
        ret = -wb->error;
    }

    if (wb->len) {
        struct ml_target t;
        fork_names(wb->volume, fp, &t);
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "File '%s': %zu written bytes lost: could not be sent",
                       t.name, wb->len);
        lose_held(wb);
    }

    wb->ended = 1;
    pthread_mutex_unlock(&wb->lock);
    return ret;
}

/*!
 * @brief Free a fork's writes behind, once it is off the volume's list
 *
 * @param[in,out] fp  the closed fork, after its write_behind_end()
 */
void write_behind_free(struct afp_file_info *fp)
{
    struct write_behind *wb = fp->behind;
    struct write_behind_tender *t;

    if (!wb) {
        return;
    }

    t = wb->tender;
    pthread_mutex_lock(&t->lock);

    while (t->at == wb || wb->holds) {
        pthread_cond_wait(&t->left, &t->lock);
    }

    unlist(t, wb);
    uncount(wb);
    pthread_mutex_unlock(&t->lock);
    pthread_mutex_destroy(&wb->lock);
    free(wb->held);
    free(wb);
    fp->behind = NULL;
}
