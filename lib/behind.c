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
 * @brief An open data fork's writes behind: its bytes sent before their
 *        replies come, or held while a write of the fork is on its way
 *
 * Part of libafpclient's low level: the writes behind.
 * Lane: data.
 * Northbound: the mid and low levels, deferred sender and rings.
 * Southbound: the protocol, DSI and session layers, shared lane and low level.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "behind.h"
#include "did.h"
#include "forklist.h"
#include "lowlevel.h"
#include "resource.h"
#include "rings.h"

/* A piece this long leaves as it came, uncopied: Linux hands a mount no more
 * in one call, and joining such writes copies every byte */
#define BEHIND_WHOLE (1024U * 1024U)

/* send_bytes()'s answer where every write record is on its way and the
 * caller waits for none */
#define BEHIND_FULL 1

/*!
 * @brief Whether a fork's open lets it write behind, decided once
 *
 * @param[in] volume  volume of the fork
 * @param[in] fp      the fork, before its record is listed
 * @param[in] flags   the open's flags
 * @returns 1 for a data fork open for writing, with none of O_SYNC, O_DSYNC
 *          and O_DIRECT and no byte-range locks, on a mount that writes behind
 */
int behind_may(const struct afp_volume *volume, const struct afp_file_info *fp,
               int flags)
{
    return fp->resource == AFP_META_NONE && volume->writebehind > 0
           && (flags & O_ACCMODE) != O_RDONLY
           && !(flags & (O_SYNC | O_DSYNC | O_DIRECT))
           && (volume->extra_flags & VOLUME_EXTRA_FLAGS_NO_LOCKING);
}

/*!
 * @brief The record of a fork's write on its way sent first, or last
 *
 * @param[in] e       the fork's entry, a write of it on its way
 * @param[in] newest  1 for the last sent
 * @returns the record's index
 */
static unsigned int write_at_edge(const struct afp_behind *e, int newest)
{
    unsigned int edge = (unsigned int) __builtin_ctzll(e->out);

    for (uint64_t out = e->out & (e->out - 1); out; out &= out - 1) {
        unsigned int i = (unsigned int) __builtin_ctzll(out);

        if (newest ? e->writes[i].order > e->writes[edge].order
                : e->writes[i].order < e->writes[edge].order) {
            edge = i;
        }
    }

    return edge;
}

/*!
 * @brief Give a fork's held run's quantum back, letting what it holds go
 *
 * @param[in,out] e  the fork's entry, under its turn
 */
static void give_quantum(struct afp_behind *e)
{
    struct afp_spare q = { e->held, e->size };

    if (e->held && rings_quanta_give(e->volume->server, &q, 1) != 0) {
        rings_quanta_free(&q, 1);
    }

    e->held = NULL;
    e->len = 0;
}

/*!
 * @brief Take a write's bytes back out of the end of a held run
 *
 * The run's pieces that left may have carried the first of them.
 *
 * @param[in,out] e     the fork's entry, under its turn
 * @param[in]     done  the bytes the write placed in the run
 */
static void take_back(struct afp_behind *e, size_t done)
{
    e->len -= done < e->len ? (unsigned int) done : e->len;

    if (e->len == 0) {
        give_quantum(e);
    }
}

/*!
 * @brief Log a fork's file with the words for what befell its bytes
 *
 * @param[in] fp    the fork, with its entry
 * @param[in] text  the words, after the file's name
 */
static void log_fork(const struct afp_file_info *fp, const char *text)
{
    struct ml_target t;
    fork_names(fp->behind->volume, fp, &t);
    log_for_client(NULL, AFPFSD, LOG_ERR, "File '%s': %s", t.name, text);
}

/*!
 * @brief Fail a fork with its first failure, letting its held bytes and their
 *        failed-attempt gate go
 *
 * @param[in,out] fp     the fork, under its turn, with its entry
 * @param[in]     error  the failure, a positive errno
 * @param[in]     text   the log's words for it, after the file's name
 */
static void fail(struct afp_file_info *fp, int error, const char *text)
{
    if (__atomic_load_n(&fp->failure, __ATOMIC_RELAXED) == 0) {
        __atomic_store_n(&fp->failure, error, __ATOMIC_RELEASE);
        log_fork(fp, text);
    }

    give_quantum(fp->behind);
    fp->gated = 0;
}

/*!
 * @brief The failure a write's answer gives its fork
 *
 * @param[in] w   the write
 * @param[in] rc  its call's result
 * @returns 0, or a positive errno: ll_write_errno()'s for a refusal, ENOSPC
 *          for a reply that ends inside the write's bytes, EIO for the rest
 */
static int answer_errno(const struct afp_write *w, int rc)
{
    if (rc != kFPNoErr) {
        return ll_write_errno(rc);
    }

    if (w->reply == w->at + w->len) {
        return 0;
    }

    return w->reply >= w->at && w->reply < w->at + w->len ? ENOSPC : EIO;
}

/*!
 * @brief Take a write's answer: the fork dirty, its file's record forgotten
 *        and the windows its bytes reach closed, its failure kept
 *
 * @param[in,out] fp  the fork, under its turn
 * @param[in]     i   the write's record, done
 * @param[in]     rc  its call's result
 */
static void answer(struct afp_file_info *fp, unsigned int i, int rc)
{
    struct afp_behind *e = fp->behind;
    int error = answer_errno(&e->writes[i], rc);
    char text[64];
    e->out &= ~(UINT64_C(1) << i);
    __atomic_store_n(&fp->dirty, 1, __ATOMIC_RELAXED);
    afpc_point(AFPC_POINT_BEHIND_ANSWER, fp);
    ll_fork_changed(e->volume, fp, e->writes[i].at, e->writes[i].len);

    if (error) {
        snprintf(text, sizeof(text), "write not acknowledged: %s",
                 strerror(error));
        fail(fp, error, text);
    }
}

/*!
 * @brief Wait for a write of a fork on its way, and take its answer
 *
 * @param[in,out] fp  the fork, under its turn
 * @param[in]     i   the write's record
 */
static void wait_write(struct afp_file_info *fp, unsigned int i)
{
    answer(fp, i, afp_call_wait(&fp->behind->writes[i].call));
}

/*!
 * @brief Take the answers of a fork's writes that have come, in any order,
 *        disarming its entry's post in the same hold of the state lock
 *
 * @param[in,out] fp  the fork, under its turn
 */
static void take_answers(struct afp_file_info *fp)
{
    struct afp_behind *e = fp->behind;
    struct afp_call *calls[64];
    unsigned int index[64];
    int results[64];
    unsigned int n = 0;
    uint64_t done;

    if (!e) {
        return;
    }

    for (uint64_t out = e->out; out; out &= out - 1) {
        index[n] = (unsigned int) __builtin_ctzll(out);
        calls[n] = &e->writes[index[n]].call;
        n++;
    }

    if (n == 0) {
        return;
    }

    done = afp_calls_done(&e->post, calls, n, results);

    for (unsigned int k = 0; k < n; k++) {
        if (done & (UINT64_C(1) << k)) {
            answer(fp, index[k], results[k]);
        }
    }
}

/*!
 * @brief End a hold of a fork's turn: the entry back where idle, else its
 *        post armed on the newest write out and queued where a try passed
 *
 * @param[in,out] fp  the fork, under its turn
 */
static void release_turn(struct afp_file_info *fp)
{
    struct afp_behind *e = fp->behind;
    struct afp_server *server = NULL;
    struct dsi_post *post = NULL;

    if (e && e->len == 0 && e->out == 0) {
        rings_behind_give(e->volume->server, fp);
    } else if (e) {
        server = e->volume->server;
        post = &e->post;

        if (e->out) {
            afp_post_arm(post, &e->writes[write_at_edge(e, 1)].call);
        }
    }

    if (afp_turn_release(&fp->send_turn) && post) {
        afpc_dsi_post_queue(server, &post, 1);
    }
}

/*!
 * @brief The forget's gate: a fork whose number is 0 that holds bytes fails
 *        with EIO, the bytes let go
 *
 * @param[in,out] fp  the fork, under its turn, its answers taken
 * @returns 1 for a number of 0
 */
static int forgotten(struct afp_file_info *fp)
{
    if (__atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE) != 0) {
        return 0;
    }

    if (fp->behind && fp->behind->len > 0) {
        fail(fp, EIO, "written bytes not acknowledged before the new session");
    }

    return 1;
}

/*!
 * @brief Take a fork's send turn, then the answers that have come and the
 *        forget's gate
 *
 * @param[in,out] fp  the fork
 * @returns 1 for a number of 0
 */
static int take_turn(struct afp_file_info *fp)
{
    afp_turn_take(&fp->send_turn);
    take_answers(fp);
    return forgotten(fp);
}

/*!
 * @brief Take a fork's send turn where it is free, as take_turn() does
 *
 * @param[in,out] fp  the fork
 * @returns 1 where it took the turn
 */
static int try_turn(struct afp_file_info *fp)
{
    if (!afp_turn_try(&fp->send_turn)) {
        return 0;
    }

    take_answers(fp);
    forgotten(fp);
    return 1;
}

/*!
 * @brief Read a refused send's reason after the fork's number, keeping the
 *        failed-attempt gate where the bytes stay held
 *
 * @param[in,out] fp      the fork, under its turn, with its entry
 * @param[in]     reason  the refusal's DSI_REFUSED_* reason
 * @returns 1 for a number of 0
 */
static int refused(struct afp_file_info *fp, int reason)
{
    if (forgotten(fp)) {
        return 1;
    }

    if (reason == DSI_REFUSED_RECONNECT_FAILED && fp->behind->len > 0) {
        fp->gated = 1;
    }

    return 0;
}

/*!
 * @brief Send bytes of a fork as a write behind, once no write of the fork on
 *        its way overlaps them and its entry has a record free
 *
 * @param[in,out] fp      the fork, under its turn, with its entry
 * @param[in]     data    the bytes, the caller's again once the call returns
 * @param[in]     at      where they go
 * @param[in]     len     how many, a quantum at most
 * @param[in]     waits   1 to wait for the oldest write where every record is
 *                        on its way, 0 to answer BEHIND_FULL
 * @param[out]    reason  receives a refusal's DSI_REFUSED_* reason
 * @returns 0 once sent, BEHIND_FULL, the fork's failure as a negative errno,
 *          or the send's refusal
 */
static int send_bytes(struct afp_file_info *fp, const char *data, uint64_t at,
                      uint64_t len, int waits, int *reason)
{
    struct afp_behind *e = fp->behind;
    struct afp_write *w;
    unsigned int i;
    int rc;
    *reason = DSI_REFUSED_NONE;

    for (uint64_t out = e->out; out; out &= out - 1) {
        i = (unsigned int) __builtin_ctzll(out);

        if (e->writes[i].at < at + len
                && at < e->writes[i].at + e->writes[i].len) {
            wait_write(fp, i);
        }
    }

    if ((unsigned int) __builtin_popcountll(e->out) == e->volume->writebehind) {
        if (!waits) {
            return BEHIND_FULL;
        }

        wait_write(fp, write_at_edge(e, 0));
    }

    if ((rc = -__atomic_load_n(&fp->failure, __ATOMIC_RELAXED)) != 0) {
        return rc;
    }

    i = (unsigned int) __builtin_ctzll(~e->out);
    w = &e->writes[i];
    w->at = at;
    w->len = len;
    w->reply = 0;
    w->order = e->sent++;

    if (afpc_point(AFPC_POINT_BEHIND_SEND, fp) != 0) {
        return AFP_NEVER_LEFT;
    }

    rc = afp_writeext_ask(e->volume->server,
                          __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED),
                          __atomic_load_n(&fp->session, __ATOMIC_RELAXED),
                          at, len, data, &w->call, &w->reply);

    if (rc != 0) {
        *reason = afp_call_refusal(&w->call);
        return rc;
    }

    e->out |= UINT64_C(1) << i;
    fp->gated = 0;
    return 0;
}

/*!
 * @brief Send a fork's held run, in pieces of the connection's quantum
 *
 * A piece that leaves goes out of the run; its quantum goes back once the run
 * is all sent.
 *
 * @param[in,out] fp      the fork, under its turn, with bytes held
 * @param[in]     waits   1 to wait for writes on their way, 0 to keep held
 *                        what no free record takes
 * @param[out]    reason  receives a refusal's DSI_REFUSED_* reason
 * @returns 0, the fork's failure as a negative errno, or the send's refusal
 */
static int send_held(struct afp_file_info *fp, int waits, int *reason)
{
    struct afp_behind *e = fp->behind;
    uint64_t quantum = __atomic_load_n(&e->volume->server->quantum,
                                       __ATOMIC_RELAXED);

    while (e->len > 0) {
        uint64_t piece = quantum > 0 && quantum < e->len ? quantum : e->len;
        int rc = send_bytes(fp, e->held, e->at, piece, waits, reason);

        if (rc == BEHIND_FULL) {
            return 0;
        }

        if (rc != 0) {
            return rc;
        }

        e->at += piece;
        e->len -= (unsigned int) piece;
        memmove(e->held, e->held + piece, e->len);
    }

    give_quantum(e);
    return 0;
}

/*!
 * @brief Land a fork's bytes: send its held run where allowed, then wait for
 *        every write of it on its way
 *
 * @param[in,out] fp      the fork, under its turn, its number read
 * @param[in,out] sends   1 to send the held run; set to 0 at a refused send,
 *                        where the fork's number is not 0
 * @param[out]    reason  receives a refusal's DSI_REFUSED_* reason
 * @returns 0, or -EIO where bytes stay held
 */
static int land(struct afp_file_info *fp, int *sends, int *reason)
{
    const struct afp_behind *e = fp->behind;
    *reason = DSI_REFUSED_NONE;

    if (!e) {
        return 0;
    }

    /* A refusal ends the sends even where a wait below then fails the fork. */
    if (*sends && e->len > 0 && send_held(fp, 1, reason) != 0
            && __atomic_load_n(&fp->failure, __ATOMIC_RELAXED) == 0
            && !refused(fp, *reason)) {
        *sends = 0;
    }

    while (e->out) {
        wait_write(fp, write_at_edge(e, 0));
    }

    return e->len > 0 ? -EIO : 0;
}

/*!
 * @brief Write through: a fork's bytes landed first, then the write waits for
 *        its own answer, as on a fork that never writes behind
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     data    the bytes
 * @param[in]     size    how many
 * @param[in]     offset  where they go, but for an append
 * @param[in]     append  1 for an append, to the server's end of the fork
 * @param[in,out] fp      the fork, under its turn, its number read
 * @returns the bytes written, or a negative errno: the fork's failure, -EIO
 *          where held bytes do not leave first, or ll_write()'s
 */
static int write_through(struct afp_volume *volume, const char *data,
                         size_t size, off_t offset, int append,
                         struct afp_file_info *fp)
{
    size_t written = 0;
    int sends = 1;
    int reason;
    int ret = land(fp, &sends, &reason);

    if (ret == 0) {
        ret = -__atomic_load_n(&fp->failure, __ATOMIC_RELAXED);
    }

    if (ret == 0) {
        ret = ll_write(volume, data, size, offset, append, fp, &written);
    }

    return ret < 0 ? ret : (int) written;
}

/*!
 * @brief Copy bytes into a new held run, a quantum of the connection's
 *
 * @param[in,out] e        the fork's entry, under its turn, holding none
 * @param[in]     quantum  the connection's quantum, at least len
 * @param[in]     data     the bytes
 * @param[in]     at       where they go
 * @param[in]     len      how many
 * @returns 0, or -ENOMEM where no quantum can be had
 */
static int hold(struct afp_behind *e, uint64_t quantum, const char *data,
                uint64_t at, uint64_t len)
{
    e->held = rings_quantum_take(e->volume->server, quantum);

    if (!e->held) {
        return -ENOMEM;
    }

    e->size = (unsigned int) quantum;
    e->at = at;
    e->len = (unsigned int) len;
    memcpy(e->held, data, len);
    return 0;
}

/*!
 * @brief Write a fork's bytes behind: whole pieces as they came, a short rest
 *        held while a write of the fork is on its way, else sent at once
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     data    the bytes, the caller's again once the call returns
 * @param[in]     size    how many
 * @param[in]     at      where they go
 * @param[in,out] fp      the fork, under its turn, its number read
 * @returns size, or a negative errno: the fork's failure, -EIO where the
 *          bytes could not leave, or ll_write()'s for a write that goes
 *          through
 */
static int write_held(struct afp_volume *volume, const char *data, size_t size,
                      uint64_t at, struct afp_file_info *fp)
{
    uint64_t quantum = __atomic_load_n(&volume->server->quantum,
                                       __ATOMIC_RELAXED);
    uint64_t whole = quantum < BEHIND_WHOLE ? quantum : BEHIND_WHOLE;
    struct afp_behind *e = fp->behind;
    int reason = DSI_REFUSED_NONE;
    size_t done = 0;
    int rc;

    if (!e) {
        e = fork_behind_take(volume, fp);
    }

    if (!e || quantum == 0) {
        return write_through(volume, data, size, (off_t) at, 0, fp);
    }

    if (e->len > 0) {
        if (at == e->at + e->len) {
            done = size < e->size - e->len ? size : e->size - e->len;
            memcpy(e->held + e->len, data, done);
            e->len += (unsigned int) done;
        }

        if ((done == 0 || e->len == e->size || e->out == 0)
                && (rc = send_held(fp, 1, &reason)) != 0) {
            if (__atomic_load_n(&fp->failure, __ATOMIC_RELAXED)) {
                return rc;
            }

            /* A write that filled the run with its last byte is held whole. */
            if (done < size) {
                take_back(e, done);
            }

            if (refused(fp, reason) || done < size) {
                return -EIO;
            }
        }
    }

    while (done < size) {
        uint64_t part = size - done < quantum ? size - done : quantum;

        if (part >= whole || (e->out == 0 && e->len == 0)) {
            rc = send_bytes(fp, data + done, at + done, part, 1, &reason);

            if (rc == 0) {
                done += part;
                continue;
            }

            if (__atomic_load_n(&fp->failure, __ATOMIC_RELAXED)) {
                return rc;
            }

            if (refused(fp, reason) || part >= whole) {
                return -EIO;
            }
        }

        /* No quantum to hold it: the rest waits for its own answer. */
        if (hold(e, quantum, data + done, at + done, part) != 0) {
            rc = write_through(volume, data + done, size - done,
                               (off_t)(at + done), 0, fp);
            return rc < 0 ? rc : (int) size;
        }

        fp->gated |= reason == DSI_REFUSED_RECONNECT_FAILED;
        done += part;
    }

    afp_raise(&e->end, at + size);
    return (int) size;
}

/*!
 * @brief Write to a fork that may write behind, under its send turn
 *
 * An append and a session that winds down or sleeps send the write through,
 * once the fork's bytes have landed.
 *
 * @param[in]     volume   volume of the fork
 * @param[in]     data     the bytes, the caller's again once the call returns
 * @param[in]     size     how many
 * @param[in]     offset   where they go, but for an append
 * @param[in]     append   1 for an append, to the server's end of the fork
 * @param[in]     through  1 to send it through, as the file's other writers'
 *                         bytes have landed first
 * @param[in,out] fp       the fork, which may write behind
 * @returns the bytes written, or a negative errno: the fork's failure, -EIO
 *          for a fork without a number or bytes that could not leave, or
 *          ll_write()'s for a write that goes through
 */
int behind_write(struct afp_volume *volume, const char *data, size_t size,
                 off_t offset, int append, int through,
                 struct afp_file_info *fp)
{
    int failure;
    int forgot;
    int ret;
    afpc_point(AFPC_POINT_BEHIND_TURN, fp);
    forgot = take_turn(fp);
    afpc_point(AFPC_POINT_BEHIND_HELD, fp);
    failure = __atomic_load_n(&fp->failure, __ATOMIC_RELAXED);

    /* Before the forget's EIO: the fork's fsync(2) and close(2) give it too. */
    if (failure) {
        ret = -failure;
    } else if (forgot) {
        ret = -EIO;
    } else if (through || append || size == 0
               || afp_server_writes_through(volume->server)) {
        ret = write_through(volume, data, size, offset, append, fp);
    } else {
        ret = write_held(volume, data, size, (uint64_t) offset, fp);

        if (ret > 0) {
            afp_raise(&fp->size, (uint64_t) offset + size);
        }
    }

    release_turn(fp);
    return ret;
}

/*!
 * @brief Drain forks a scan referenced, one turn at a time, dropping each
 *        reference after its fork's release
 *
 * A refused send of a held run ends the drain: the forks after it keep their
 * bytes.
 *
 * @param[in,out] forks   the forks
 * @param[in]     n       their count
 * @param[out]    failed  set to 1 where a send met a failed reconnect
 * @returns 0, or -EIO after a refused send
 */
static int drain_forks(struct afp_file_info **forks, unsigned int n,
                       int *failed)
{
    int sends = 1;

    for (unsigned int i = 0; i < n; i++) {
        struct afp_file_info *fp = forks[i];
        int reason;

        if (sends) {
            take_turn(fp);
            land(fp, &sends, &reason);
            *failed |= reason == DSI_REFUSED_RECONNECT_FAILED;
            release_turn(fp);
        }

        fork_record_put(fp);
    }

    return sends ? 0 : -EIO;
}

/*!
 * @brief Drain the forks of a volume-wide drain, one turn at a time, dropping
 *        each reference after its fork's release
 *
 * A refused send of a held run ends the sends; each later fork's turn still
 * takes its answers and waits for its writes on their way.
 *
 * @param[in,out] forks   the forks
 * @param[in]     n       their count
 * @param[in]     text    the log's words for a fork left holding bytes, or
 *                        NULL for no line
 * @param[in,out] failed  gains the forks found failed
 * @returns the forks left holding bytes
 */
int behind_drain_volume(struct afp_file_info **forks, unsigned int n,
                        const char *text, int *failed)
{
    int sends = 1;
    int held = 0;

    for (unsigned int i = 0; i < n; i++) {
        struct afp_file_info *fp = forks[i];
        int reason;
        take_turn(fp);

        if (land(fp, &sends, &reason) != 0) {
            held++;

            if (text) {
                log_fork(fp, text);
            }
        }

        *failed += __atomic_load_n(&fp->failure, __ATOMIC_RELAXED) != 0;
        release_turn(fp);
        fork_record_put(fp);
    }

    return held;
}

/*!
 * @brief Drain a file's forks, found in the write-behind ring
 *
 * @param[in,out] volume  volume of the file
 * @param[in]     file    the file
 * @param[out]    failed  set to 1 where a send met a failed reconnect
 * @returns 0, or -EIO after a refused send
 */
static int drain(struct afp_volume *volume, const struct afp_behind_file *file,
                 int *failed)
{
    struct afp_file_info *forks[AFP_RING_ENTRIES];
    unsigned int n = rings_behind_refs(volume->server, file, forks);
    afpc_point(AFPC_POINT_BEHIND_REFS, volume->server);
    return drain_forks(forks, n, failed);
}

/*!
 * @brief Drain the forks of an open fork's file, by its node ID, or with none
 *        every fork of its directory
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the fork
 * @returns 0, or -EIO after a refused send
 */
static int drain_fork_file(struct afp_volume *volume,
                           const struct afp_file_info *fp)
{
    struct ml_target t;
    uint32_t cnid = fork_names(volume, fp, &t);
    const struct afp_behind_file file = { cnid, t.did, 0 };
    int failed = 0;
    return drain(volume, &file, &failed);
}

/*!
 * @brief Drain the forks of an open fork's file
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the fork
 * @returns 0, or -EIO after a refused send
 */
int behind_drain_file(struct afp_volume *volume,
                      const struct afp_file_info *fp)
{
    if (rings_behind_taken(volume->server) == 0) {
        return 0;
    }

    return drain_fork_file(volume, fp);
}

/*!
 * @brief Drain the forks of a read's file
 *
 * With no other writer of the file and no entry of its own, no fork of the
 * file can hold bytes from a write(2) that returned before the read.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the reading fork
 * @returns 0, or -EIO after a refused send
 */
int behind_drain_read(struct afp_volume *volume,
                      const struct afp_file_info *fp)
{
    if (rings_behind_taken(volume->server) == 0
            || (!__atomic_load_n(&fp->writer_gate, __ATOMIC_ACQUIRE)
                && !__atomic_load_n(&fp->behind, __ATOMIC_ACQUIRE))) {
        return 0;
    }

    return drain_fork_file(volume, fp);
}

/*!
 * @brief The file at a resolved path, by its record's node ID, or else by its
 *        directory and name
 *
 * @param[in]  t     the path
 * @param[in]  cnid  the record's node ID, or 0 for none
 * @param[out] file  receives the file
 */
static void path_file(const struct ml_target *t, uint32_t cnid,
                      struct afp_behind_file *file)
{
    file->cnid = cnid;
    file->did = t->did;
    file->hash = cnid ? 0 : rings_name_hash(t->name);
}

/*!
 * @brief Drain the forks of the file at a path whose node ID the caller knows
 *
 * @param[in,out] volume  volume of the file
 * @param[in]     t       the path
 * @param[in]     cnid    its node ID, or 0 to match by its directory and name
 * @returns 0, or -EIO after a refused send
 */
int behind_drain_path(struct afp_volume *volume, const struct ml_target *t,
                      uint32_t cnid)
{
    struct afp_behind_file file;
    int failed = 0;
    path_file(t, cnid, &file);
    return drain(volume, &file, &failed);
}

/*!
 * @brief Drain the forks of the file at a path before a request that changes
 *        it
 *
 * @param[in,out] volume  volume of the file
 * @param[in]     t       the path
 * @returns 0, or -EIO after a refused send
 */
int behind_drain_name(struct afp_volume *volume, const struct ml_target *t)
{
    if (rings_behind_taken(volume->server) == 0) {
        return 0;
    }

    return behind_drain_path(volume, t,
                             dir_cache_node_id(volume, t->did, t->name));
}

/*!
 * @brief Drain the forks of a stat's file, copying the write-behind ring
 *        wherever the drain answers other than 0
 *
 * @param[in,out] volume  volume of the file
 * @param[in]     t       the stat's path
 * @param[in]     cnid    its record's node ID, or 0 for none
 * @param[out]    copy    receives the copy
 * @returns 0, -EIO after a refused send, or AFP_DRAIN_RECONNECT_FAILED after
 *          a send that met a failed reconnect
 */
int behind_stat(struct afp_volume *volume, const struct ml_target *t,
                uint32_t cnid, struct afp_behind_copy *copy)
{
    struct afp_behind_file file;
    int failed = 0;
    int ret;
    path_file(t, cnid, &file);
    ret = drain(volume, &file, &failed);

    if (failed) {
        ret = AFP_DRAIN_RECONNECT_FAILED;
    }

    if (ret != 0) {
        behind_copy(volume->server, copy);
    }

    return ret;
}

/*!
 * @brief The copy's rule: a fork that raises a length, its failure clear and
 *        its number other than 0
 *
 * @param[in] fp  the fork of a taken entry, under the ring's lock
 * @returns 1 where it raises one
 */
static int raises(const struct afp_file_info *fp)
{
    return __atomic_load_n(&fp->failure, __ATOMIC_ACQUIRE) == 0
           && __atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE) != 0;
}

/*!
 * @brief Copy the write-behind ring, for a stat's or a listing's lengths
 *
 * @param[in]  server  the server
 * @param[out] copy    receives the copy
 */
void behind_copy(struct afp_server *server, struct afp_behind_copy *copy)
{
    rings_copy_behind(server, raises, copy);
}

/*!
 * @brief The larger of a file's length and the ends its writes behind reach,
 *        from a copy of the write-behind ring
 *
 * A fork with no node ID is the file's where its directory and name's hash
 * match.
 *
 * @param[in] copy    the copy
 * @param[in] cnid    the file's node ID, or 0
 * @param[in] did     its directory
 * @param[in] name    its name, in the cache's form
 * @param[in] length  the length it shows
 * @returns the length to show
 */
static uint64_t raised(const struct afp_behind_copy *copy, uint32_t cnid,
                       uint32_t did, const char *name, uint64_t length)
{
    uint64_t hash = 0;
    unsigned int i;

    for (i = cnid ? rings_key_find(copy->keys, copy->count, cnid)
             : copy->count;
            i < copy->count && copy->keys[i].key == cnid; i++) {
        uint64_t end = copy->ends[copy->keys[i].number];
        length = end > length ? end : length;
    }

    for (i = rings_key_find(copy->keys, copy->count, 1);
            i < copy->count && copy->keys[i].key == 1; i++) {
        unsigned int n = copy->keys[i].number;

        if (copy->names[n].did != did) {
            continue;
        }

        if (hash == 0) {
            hash = rings_name_hash(name);
        }

        if (copy->names[n].hash == hash && copy->ends[n] > length) {
            length = copy->ends[n];
        }
    }

    return length;
}

/*!
 * @brief Show a stat's file at the length its writes behind reach
 *
 * @param[in]     copy  a copy of the write-behind ring
 * @param[in]     did   the file's directory
 * @param[in]     name  its name, in the cache's form
 * @param[in,out] e     its parameters, as the stat answers them
 */
void behind_raise(const struct afp_behind_copy *copy, uint32_t did,
                  const char *name, struct afp_dirent *e)
{
    if (!e->isdir) {
        e->size = raised(copy, (e->valid & kFPNodeIDBit) ? e->cnid : 0, did,
                         name, e->size);
    }
}

/*!
 * @brief Show each listed file at the length its writes behind reach
 *
 * @param[in]     copy  a copy of the write-behind ring taken before the
 *                      listing's first page's request
 * @param[in,out] l     the listing
 */
void behind_raise_listing(const struct afp_behind_copy *copy,
                          struct afp_listing *l)
{
    for (uint32_t i = 0; i < l->count && copy->count > 0; i++) {
        struct afp_dirent *e = &l->entries[i];
        behind_raise(copy, (e->valid & kFPParentDirIDBit) ? e->parent_did : 0,
                     afp_dirent_name(l, e), e);
    }
}

/*!
 * @brief A release's or free's step: the fork's writes answered, its held
 *        bytes sent as the gate allows or let go, its entry given back
 *
 * @param[in,out] fp      the fork, which may write behind
 * @param[in]     drains  1 for the release, which sends its held bytes unless
 *                        a failed attempt gates them
 * @param[out]    gated   receives 1 where the failed-attempt gate was set, or
 *                        the drain met a failed reconnect
 * @returns 0, the fork's failure as a negative errno, or -EIO where held bytes
 *          were let go
 */
int behind_release(struct afp_file_info *fp, int drains, int *gated)
{
    struct afp_behind *e;
    int failure;
    int reason;
    int sends;
    int ret = 0;
    take_turn(fp);
    e = fp->behind;
    sends = drains && !fp->gated;

    if (land(fp, &sends, &reason) != 0) {
        struct ml_target t;
        fork_names(e->volume, fp, &t);
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "File '%s': %u written bytes lost: could not be sent",
                       t.name, e->len);
        give_quantum(e);
        ret = -EIO;
    }

    *gated = fp->gated || reason == DSI_REFUSED_RECONNECT_FAILED;
    failure = __atomic_load_n(&fp->failure, __ATOMIC_RELAXED);
    release_turn(fp);
    return failure ? -failure : ret;
}

/*!
 * @brief Send what a fork holds and wait for its writes, for close(2)
 *
 * @param[in,out] fp  the fork, which may write behind
 * @returns 0, the fork's failure as a negative errno, or -EIO where bytes
 *          stay held
 */
int behind_flush(struct afp_file_info *fp)
{
    int sends = 1;
    int failure;
    int reason;
    int ret;
    take_turn(fp);
    ret = land(fp, &sends, &reason);
    /* The release makes no second attempt, though a wait failed the fork. */
    fp->gated |= reason == DSI_REFUSED_RECONNECT_FAILED;
    failure = __atomic_load_n(&fp->failure, __ATOMIC_RELAXED);
    release_turn(fp);
    return failure ? -failure : ret;
}

/*!
 * @brief A fork's failure, read under its turn
 *
 * @param[in,out] fp  the fork, which may write behind
 * @returns 0, or the failure, a positive errno
 */
int behind_failure(struct afp_file_info *fp)
{
    int failure;
    take_turn(fp);
    failure = __atomic_load_n(&fp->failure, __ATOMIC_RELAXED);
    release_turn(fp);
    return failure;
}

/*!
 * @brief Act on a write-behind entry's post: take its fork's answers, then
 *        send its held run where no write of it is out
 *
 * It waits for no reply. A refused send drops the queued write-behind posts:
 * the event that ends the refusal's cause queues the server's post.
 *
 * @param[in,out] server  the entry's server
 * @param[in]     number  its post's number
 */
void behind_act(struct afp_server *server, unsigned int number)
{
    struct afp_file_info *fp = rings_behind_fork(server, number);
    const struct afp_behind *e;
    int reason;

    if (!fp) {
        return;
    }

    afpc_point(AFPC_POINT_BEHIND_ACT, fp);

    if (try_turn(fp)) {
        e = fp->behind;

        if (e && e->len > 0 && e->out == 0 && send_held(fp, 0, &reason) != 0) {
            refused(fp, reason);
            afpc_dsi_port_drop(server, AFP_POST_BEHIND, AFP_POST_SERVER);
        }

        release_turn(fp);
    }

    fork_record_put(fp);
}
