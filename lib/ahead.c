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
 * @brief The reads of an open fork asked for ahead of a sequential reader
 *
 * Part of the low level: an open fork's reads ahead.
 * Lane: data.
 * Northbound: the mid and low levels.
 * Southbound: the directory cache, the protocol layer and the DSI layer.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "ahead.h"
#include "did.h"
#include "dsi.h"
#include "forklist.h"
#include "utils.h"

/* A read of the window, on its way or answered */
struct ahead_read {
    struct dsi_request request;
    struct afp_rx_buffer rx;
    int waited;
    int result;
    /* The range asked for, a quantum at most, and the bytes given to reads */
    uint64_t offset;
    size_t len;
    size_t taken;
    /* When the read went out, on the monotonic clock */
    int64_t asked_ms;
};

/* The reads of an open fork asked for ahead of its reader */
struct read_ahead {
    pthread_mutex_t lock;
    /* Where the fork's last read ended: a read from there continues it */
    uint64_t next;
    /* The bytes read in a row up to next */
    uint64_t run;
    /* count reads from start to end, in a ring of window slots from first */
    unsigned int first;
    unsigned int count;
    unsigned int window;
    uint64_t start;
    uint64_t end;
    size_t quantum;
    /* The prefetch: the longest file read whole, a quarter of a longer one's
     * first reach */
    uint64_t whole;
    /* Where the open window reaches at least */
    uint64_t least;
    /* The reads' bytes, NULL while no window is open */
    char *buffer;
    /* A read of the window came back short */
    int ended;
    /* The file changed or a read left to the caller failed; set without lock */
    int changed;
    /* Modification time the mount last showed, under the fork-list lock */
    int64_t mod_ns;
    /* The length it showed, UINT64_MAX before; written under that lock */
    uint64_t limit;
    /* When the last look that found the file ended */
    int64_t looked_ms;
    /* Looks in a row that found the fork's name without its file */
    unsigned int unnamed;
    struct ahead_read reads[];
};

/* A read or a run of as many opens a window; a smaller read goes as it is */
#define READ_AHEAD_MIN_RUN 65536

/* The kernel's attribute time, in ms: a read of older bytes looks first */
#define READ_AHEAD_LOOK_MS 1000

/* The looks in a row that find a fork's name without its file before the
 * fork reads ahead no more: this mount's own rename beside a look is one */
#define READ_AHEAD_UNNAMED_LOOKS 2

/* macOS has no O_DIRECT, and F_NOCACHE, an fcntl, never reaches the daemon */
#ifndef O_DIRECT
#define O_DIRECT 0
#endif

/*!
 * @brief Wait for a read of the window, once
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] r       the read
 */
static void wait_read(struct afp_volume *volume, struct ahead_read *r)
{
    if (!r->waited) {
        r->result = afpc_dsi_wait(volume->server, &r->request);
        r->waited = 1;
    }
}

/*!
 * @brief Close a window, and let its buffer go
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] ra      the fork's reads ahead
 */
static void close_window(struct afp_volume *volume, struct read_ahead *ra)
{
    for (unsigned int k = 0; k < ra->count; k++) {
        struct ahead_read *r = &ra->reads[(ra->first + k) % ra->window];

        if (!r->waited) {
            (void) afpc_dsi_abandon(volume->server, &r->request);
        }
    }

    ra->count = 0;
    free(ra->buffer);
    ra->buffer = NULL;
}

/*!
 * @brief Ask for the bytes after the window's end
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     fp      the open fork
 * @param[in,out] ra      its reads ahead, with a buffer and a free place
 * @param[in]     len     how many, a quantum at most
 * @returns 0 once the read is on its way, or -1 with the window unchanged
 */
static int ask(struct afp_volume *volume, struct afp_file_info *fp,
               struct read_ahead *ra, size_t len)
{
    unsigned int slot = (ra->first + ra->count) % ra->window;
    struct ahead_read *r = &ra->reads[slot];
    memset(&r->rx, 0, sizeof(r->rx));
    r->rx.data = ra->buffer + (size_t) slot * ra->quantum;
    r->rx.maxsize = (unsigned int) len;
    r->waited = 0;
    r->result = 0;
    r->offset = ra->end;
    r->len = len;
    r->taken = 0;
    r->asked_ms = monotonic_ms();

    if (afp_readext_async(volume, &r->request, fork_number(volume, fp),
                          ra->end, len, &r->rx) != 0) {
        return -1;
    }

    ra->count++;
    ra->end += len;
    return 0;
}

/*!
 * @brief Ask for the quanta that a read and the bytes ahead of it reach
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     fp      the open fork
 * @param[in,out] ra      its reads ahead, with a buffer
 * @param[in]     at      where the read starts, at or after the window's start
 * @param[in]     limit   the length the mount last showed, where no read starts
 * @returns 0, or -1 for a request that did not go out
 */
static int fill_window(struct afp_volume *volume, struct afp_file_info *fp,
                       struct read_ahead *ra, uint64_t at, uint64_t limit)
{
    uint64_t reach = max(at + ra->run, ra->least);
    uint64_t quanta = (reach - ra->start + ra->quantum - 1) / ra->quantum;
    uint64_t upto = ra->start + quanta * ra->quantum;
    /* The connection's quantum may be smaller after a reconnect. */
    uint64_t most = min((uint64_t) ra->quantum,
                        (uint64_t) volume->server->quantum);

    /* A byte past the length shown has the server tell the file ends there. */
    if (upto >= limit) {
        upto = limit + 1;
    }

    while (ra->end < min(upto, limit) && ra->count < ra->window
            && !ra->ended) {
        if (ask(volume, fp, ra, (size_t) min(upto - ra->end, most)) != 0) {
            return -1;
        }
    }

    return 0;
}

/*!
 * @brief Open a window at an offset, with its buffer and no read
 *
 * @param[in,out] ra      the fork's reads ahead, the window closed
 * @param[in]     offset  where the window starts
 * @param[in]     reach   how far past offset the window reaches at least
 */
static void open_window(struct read_ahead *ra, uint64_t offset,
                        uint64_t reach)
{
    if ((ra->buffer = malloc(ra->window * ra->quantum)) == NULL) {
        return;
    }

    ra->first = 0;
    ra->start = offset;
    ra->end = offset;
    ra->least = offset + reach;
    ra->ended = 0;
}

/*!
 * @brief Take the window's first reads off it once their bytes are given
 *
 * The kernel's reads come in no certain order, and a range may come twice:
 * a read stays until the reader is past it.
 *
 * @param[in,out] ra  the fork's reads ahead
 */
static void slide_window(struct read_ahead *ra)
{
    while (ra->count) {
        const struct ahead_read *r = &ra->reads[ra->first];

        if (!r->waited || r->taken < r->rx.size
                || ra->next < r->offset + r->rx.size) {
            break;
        }

        ra->first = (ra->first + 1) % ra->window;
        ra->start = r->offset + r->len;
        ra->count--;
    }
}

/*!
 * @brief Find the window's read that holds an offset
 *
 * @param[in,out] ra  the fork's reads ahead
 * @param[in]     at  the offset
 * @returns the read, or NULL for an offset outside the window
 */
static struct ahead_read *read_at(struct read_ahead *ra, uint64_t at)
{
    for (unsigned int k = 0; k < ra->count; k++) {
        struct ahead_read *r = &ra->reads[(ra->first + k) % ra->window];

        if (at >= r->offset && at < r->offset + r->len) {
            return r;
        }
    }

    return NULL;
}

/*!
 * @brief Whether what a name holds can be an open fork's file
 *
 * @param[in] cnid  the fork's node ID, or 0 where its open gave none
 * @param[in] e     the parameters the server gave for the fork's name
 * @returns 1 when it can, 0 for a folder or two known node IDs that differ
 */
static int holds_the_forks_file(unsigned int cnid, const struct afp_dirent *e)
{
    if (e->isdir) {
        return 0;
    }

    return cnid == 0 || !(e->valid & kFPNodeIDBit) || e->cnid == cnid;
}

/*!
 * @brief Ask the server about the file before a window gives old bytes
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the open fork
 * @param[in,out] ra      its reads ahead
 * @param[in]     at      where the read starts
 * @returns 0, or -1 for a failed look, which closes the window and ends the run
 */
static int look_again(struct afp_volume *volume,
                      const struct afp_file_info *fp, struct read_ahead *ra,
                      uint64_t at)
{
    const struct ahead_read *r = read_at(ra, at);
    struct ml_target t;
    struct afp_dirent e;
    int64_t now = monotonic_ms();
    unsigned int cnid;
    int rc;

    if (r == NULL || now - r->asked_ms <= READ_AHEAD_LOOK_MS
            || now - ra->looked_ms <= READ_AHEAD_LOOK_MS) {
        return 0;
    }

    cnid = fork_names(volume, fp, &t);
    memset(&e, 0, sizeof(e));
    rc = dir_cache_fetch(volume, t.did, t.name, &e);

    if (rc == -ENOENT || (rc == 0 && !holds_the_forks_file(cnid, &e))) {
        ra->unnamed++;
        rc = -ENOENT;
    } else if (rc == 0) {
        ra->unnamed = 0;
    }

    if (rc != 0) {
        close_window(volume, ra);
        ra->next = 0;
        return -1;
    }

    /* The answer's time: a slow look is not followed by another at once. */
    ra->looked_ms = monotonic_ms();
    read_ahead_shown(volume, t.did, t.name, &e);
    return 0;
}

/*!
 * @brief Let an open data fork read ahead
 *
 * @param[in,out] volume  volume of the fork
 * @param[in,out] fp      the open fork
 * @param[in]     flags   the open's flags
 */
void read_ahead_start(struct afp_volume *volume, struct afp_file_info *fp,
                      int flags)
{
    struct read_ahead *ra;
    struct ml_target t;
    struct afp_dirent e;

    if (fp->resource || (flags & O_DIRECT)
            || (flags & O_ACCMODE) == O_WRONLY || volume->readahead < 1
            || volume->server->quantum == 0
            || volume->server->using_version->av_number < 30
            || (ra = calloc(1, sizeof(*ra) + volume->readahead
                            * sizeof(ra->reads[0]))) == NULL) {
        return;
    }

    pthread_mutex_init(&ra->lock, NULL);
    ra->quantum = volume->server->quantum;
    /* The window's buffer is one allocation. */
    ra->window = (unsigned int) min((size_t) volume->readahead,
                                    SIZE_MAX / ra->quantum);
    ra->whole = (uint64_t) max(volume->prefetch, 1U) * ra->quantum;
    ra->limit = UINT64_MAX;
    fork_names(volume, fp, &t);

    if ((dir_cache_lookup(volume, t.did, t.name, &e) & DIR_CACHE_STAT)
            && (e.valid & kFPModDateBit)) {
        ra->mod_ns = e.mod_ns;
        ra->limit = e.size;
    }

    /* The fork is on the volume's list, whose walkers read the record. */
    pthread_mutex_lock(&volume->open_forks_mutex);
    fp->ahead = ra;
    pthread_mutex_unlock(&volume->open_forks_mutex);
    __atomic_add_fetch(&volume->ahead_forks, 1, __ATOMIC_RELAXED);
}

/*!
 * @brief Read from a data fork through its window of reads ahead
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the open fork
 * @param[out]    buf     receives the bytes
 * @param[in]     size    bytes to read
 * @param[in]     offset  byte offset to read from
 * @param[out]    eof     set to 1 when the read reaches the fork's end
 * @returns the bytes read, READ_AHEAD_MISS, or -EIO for a read that timed out
 */
static int read_window(struct afp_volume *volume, struct afp_file_info *fp,
                       char *buf, size_t size, off_t offset, int *eof)
{
    struct read_ahead *ra = fp->ahead;
    uint64_t at = (uint64_t) offset;
    uint64_t before;
    uint64_t limit;
    size_t done = 0;
    int follows;
    int whole;
    int ended = 0;
    int unanswered = 0;
    pthread_mutex_lock(&ra->lock);

    /* The server may be gone: no read continues the caller's. */
    if (look_again(volume, fp, ra, at) != 0) {
        pthread_mutex_unlock(&ra->lock);
        return READ_AHEAD_MISS;
    }

    /* The server answers the read after a change, which on an Apple server
     * first flushes the fork that made it. */
    if (__atomic_exchange_n(&ra->changed, 0, __ATOMIC_RELAXED)) {
        close_window(volume, ra);
        ra->next = 0;
    }

    if (ra->buffer && (at < ra->start || at > ra->end)) {
        close_window(volume, ra);
    }

    /* A read in the window continues the run, in any order the kernel reads. */
    follows = ra->buffer != NULL || (ra->next != 0 && at == ra->next);
    before = follows ? ra->run : 0;
    ra->run = before + size;
    limit = __atomic_load_n(&ra->limit, __ATOMIC_RELAXED);
    whole = limit <= ra->whole;

    if (ra->buffer == NULL && at + size < limit
            && ra->unnamed < READ_AHEAD_UNNAMED_LOOKS
            && (size >= READ_AHEAD_MIN_RUN || before >= READ_AHEAD_MIN_RUN
                || (whole && at == 0))) {
        /* No read of the caller's goes before such a window: what a read
         * does first for an Apple server is done here. */
        if (before < READ_AHEAD_MIN_RUN
                && afp_server_is_apple(volume->server)) {
            flush_dirty_forks_for_file(volume, fp);
        }

        /* A longer file's window opens with four times the prefetch. */
        open_window(ra, at, whole ? ra->whole : 4 * ra->whole);
    }

    /* Once a wait ran out, a read that ends past what is asked gets none. */
    if (ra->buffer && fill_window(volume, fp, ra, at, limit) != 0
            && afpc_dsi_waited_out(volume->server)
            && min(at + size, limit) > ra->end) {
        close_window(volume, ra);
    }

    if (read_at(ra, at) == NULL) {
        close_window(volume, ra);
        ra->next = at + size;
        pthread_mutex_unlock(&ra->lock);
        return READ_AHEAD_MISS;
    }

    while (done < size) {
        uint64_t pos = at + done;
        struct ahead_read *r = read_at(ra, pos);
        size_t inside;
        size_t take;

        if (r == NULL) {
            break;
        }

        /* Each reply read lets the window ask two more quanta: a fast
         * reader's reads on their way double each round trip. */
        if (!r->waited) {
            ra->least += 2 * ra->quantum;
        }

        wait_read(volume, r);

        if (r->result != kFPNoErr && r->result != kFPEOFErr) {
            unanswered = r->result == ETIMEDOUT;
            close_window(volume, ra);
            break;
        }

        /* A short read is the fork's end, or all the server gives. */
        if (r->rx.size != r->len) {
            ra->ended = 1;
        }

        inside = (size_t)(pos - r->offset);

        /* Past a read's bytes: the fork's end, or a rest the caller reads. */
        if (inside >= r->rx.size) {
            ended = r->result == kFPEOFErr;
            break;
        }

        take = min(size - done, r->rx.size - inside);
        memcpy(buf + done, r->rx.data + inside, take);
        r->taken += take;
        done += take;

        if (inside + take == r->rx.size && r->result == kFPEOFErr) {
            ended = 1;
            break;
        }
    }

    if (ended) {
        /* The fork may have grown: the server answers the next read there. */
        close_window(volume, ra);
        ra->next = 0;
        *eof = done > 0;
    } else if (ra->buffer == NULL) {
        /* A read of the window failed: no read continues this one. */
        ra->next = 0;
    } else {
        ra->next = max(ra->next, at + done);
        slide_window(ra);

        if (ra->count == 0 && (ra->ended || ra->end >= limit)) {
            close_window(volume, ra);
        }
    }

    pthread_mutex_unlock(&ra->lock);

    if (unanswered) {
        return -EIO;
    }

    return done ? (int) done : READ_AHEAD_MISS;
}

/*!
 * @brief Read through a fork's window, as one call of the request layer
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the open fork
 * @param[out]    buf     receives the bytes
 * @param[in]     size    bytes to read
 * @param[in]     offset  byte offset to read from
 * @param[out]    eof     set to 1 when the read reaches the fork's end
 * @returns what read_window() returns, or -EIO for a miss once a wait ran out
 */
int read_ahead(struct afp_volume *volume, struct afp_file_info *fp,
               char *buf, size_t size, off_t offset, int *eof)
{
    int ret;

    if (fp->ahead == NULL
            || __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED) == 0
            || size == 0) {
        return READ_AHEAD_MISS;
    }

    afpc_dsi_mark();
    ret = read_window(volume, fp, buf, size, offset, eof);

    /* The server's silence fails the read: the fork's next continues none. */
    if (ret == READ_AHEAD_MISS && afpc_dsi_waited_out(volume->server)) {
        read_ahead_failed(fp);
        ret = -EIO;
    }

    afpc_dsi_unmark();
    return ret;
}

/*!
 * @brief Tell the windows of a file's forks that the file changed
 *
 * Each fork closes its window at its next read; the walk waits for no reader.
 *
 * @param[in,out] volume  volume of the file
 * @param[in]     did     the file's directory
 * @param[in]     name    its name, in the UNIX form
 * @param[in]     cnid    its node ID, or 0 where it is not known
 */
void read_ahead_changed(struct afp_volume *volume, unsigned int did,
                        const char *name, unsigned int cnid)
{
    if (__atomic_load_n(&volume->ahead_forks, __ATOMIC_RELAXED) == 0) {
        return;
    }

    pthread_mutex_lock(&volume->open_forks_mutex);

    for (struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (p->ahead && fork_named(p, did, name, cnid)) {
            __atomic_store_n(&p->ahead->changed, 1, __ATOMIC_RELAXED);
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
}

/*!
 * @brief Tell the windows of a file's forks what the mount shows of the file
 *
 * The kernel drops its pages of a file shown another time or length, so
 * each fork of the file closes its window at its next read.
 *
 * @param[in,out] volume  volume of the file
 * @param[in]     did     the file's directory
 * @param[in]     name    its name, in the UNIX form
 * @param[in]     e       the file's parameters as the mount shows them
 */
void read_ahead_shown(struct afp_volume *volume, unsigned int did,
                      const char *name, const struct afp_dirent *e)
{
    unsigned int cnid = (e->valid & kFPNodeIDBit) ? e->cnid : 0;

    if (__atomic_load_n(&volume->ahead_forks, __ATOMIC_RELAXED) == 0
            || e->isdir || !(e->valid & kFPModDateBit)) {
        return;
    }

    pthread_mutex_lock(&volume->open_forks_mutex);

    for (struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        struct read_ahead *ra = p->ahead;

        if (ra && fork_named(p, did, name, cnid)
                && (ra->mod_ns != e->mod_ns || ra->limit != e->size)) {
            ra->mod_ns = e->mod_ns;
            __atomic_store_n(&ra->limit, e->size, __ATOMIC_RELAXED);
            __atomic_store_n(&ra->changed, 1, __ATOMIC_RELAXED);
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
}

/*!
 * @brief Tell a fork's reads ahead that a read left to the caller failed
 *
 * As after a change, its next read closes the window and continues none.
 *
 * @param[in,out] fp  the open fork
 */
void read_ahead_failed(struct afp_file_info *fp)
{
    struct read_ahead *ra = fp->ahead;

    if (ra) {
        __atomic_store_n(&ra->changed, 1, __ATOMIC_RELAXED);
    }
}

/*!
 * @brief Close a fork's window before the fork's close is sent
 *
 * Its reads not waited for are given up: none stays queued behind the close.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in,out] fp      the fork's record
 */
void read_ahead_stop(struct afp_volume *volume, struct afp_file_info *fp)
{
    struct read_ahead *ra = fp->ahead;

    if (ra == NULL) {
        return;
    }

    pthread_mutex_lock(&ra->lock);
    close_window(volume, ra);
    pthread_mutex_unlock(&ra->lock);
}

/*!
 * @brief Free a fork's reads ahead as its record goes
 *
 * read_ahead_stop() closed the window.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in,out] fp      the fork's record
 */
void read_ahead_free(struct afp_volume *volume, struct afp_file_info *fp)
{
    struct read_ahead *ra = fp->ahead;

    if (ra == NULL) {
        return;
    }

    pthread_mutex_destroy(&ra->lock);
    free(ra);
    fp->ahead = NULL;
    __atomic_sub_fetch(&volume->ahead_forks, 1, __ATOMIC_RELAXED);
}
