/*
 * forklist.c: some functions which help record which forks were opened.
 *
 * Copyright (C) 2008 Alex deVries <alexthepuffin@gmail.com>
 * Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief A volume's list of open forks, and the flushes and checks it serves
 *
 * The list of a volume's open forks, outside libafpclient's layers.
 * Lane: shared.
 * Northbound: the mid and low levels, session layer, rings and front ends.
 * Southbound: the protocol and DSI layers, send turn, rings, directory cache.
 */

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <string.h>

#include "afp_internal.h"
#include "behind.h"
#include "did.h"
#include "forklist.h"
#include "midlevel.h"
#include "resource.h"
#include "rings.h"
#include "utils.h"

struct dirty_fork_record {
    unsigned short forkid;
    unsigned int session;
    unsigned int resource;
};

/*!
 * @brief Test whether an open fork's record names a file
 *
 * @param[in] p         the open fork's record
 * @param[in] did       directory of the file
 * @param[in] basename  AFP name of the file in did
 * @returns 1 when the record names that file, 0 otherwise
 */
static int names_file(const struct afp_file_info *p, unsigned int did,
                      const char *basename)
{
    return p->did == did && strcmp(p->basename, basename) == 0;
}

/*!
 * @brief Test whether an open fork is a file a rename or a swap names
 *
 * A node ID matches under any spelling of the name.
 *
 * @param[in] p     the open fork's record, under the list's lock
 * @param[in] cnid  the file's node ID, or 0
 * @param[in] t     the file's directory and name
 * @returns 1 when the fork is the file's, 0 otherwise
 */
static int is_file(const struct afp_file_info *p, unsigned int cnid,
                   const struct ml_target *t)
{
    unsigned int own = __atomic_load_n(&p->cnid, __ATOMIC_RELAXED);
    return own != 0 && cnid != 0 ? own == cnid
           : names_file(p, t->did, t->afp_name);
}

/*!
 * @brief Copy an open fork's directory, names and node ID
 *
 * @param[in]  fp  the open fork's record, under the list's lock
 * @param[out] t   receives its directory and names
 * @returns its node ID, or 0
 */
static unsigned int fork_file(const struct afp_file_info *fp,
                              struct ml_target *t)
{
    t->did = fp->did;
    snprintf(t->name, sizeof(t->name), "%s", fp->name);
    snprintf(t->afp_name, sizeof(t->afp_name), "%s", fp->basename);
    return __atomic_load_n(&fp->cnid, __ATOMIC_RELAXED);
}

/*!
 * @brief Make a fork's record, holding the caller's reference
 *
 * @returns the zeroed record with its send turn and read-ahead lock, or NULL
 */
struct afp_file_info *fork_record_new(void)
{
    struct afp_file_info *fp = calloc(1, sizeof(*fp));

    if (fp) {
        afp_turn_make(&fp->send_turn);
        pthread_mutex_init(&fp->ahead_lock, NULL);
        fp->refs = 1;
    }

    return fp;
}

/*!
 * @brief Take a reference on a fork's record
 *
 * @param[in,out] fp  the record, which the caller keeps alive across the call
 */
void fork_record_get(struct afp_file_info *fp)
{
    __atomic_add_fetch(&fp->refs, 1, __ATOMIC_RELAXED);
}

/*!
 * @brief Drop a reference on a fork's record, freeing it with the last
 *
 * @param[in,out] fp  the record, or NULL
 */
void fork_record_put(struct afp_file_info *fp)
{
    if (fp && __atomic_sub_fetch(&fp->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        afp_turn_destroy(&fp->send_turn);
        pthread_mutex_destroy(&fp->ahead_lock);
        free(fp);
    }
}

/*!
 * @brief Whether two forks are one file's, of one kind
 *
 * A fork with no node ID matches each fork of its kind in its directory.
 *
 * @param[in] a  one fork, under the list's lock
 * @param[in] b  the other
 * @returns 1 when they are
 */
static int same_file(const struct afp_file_info *a,
                     const struct afp_file_info *b)
{
    unsigned int ca = __atomic_load_n(&a->cnid, __ATOMIC_RELAXED);
    unsigned int cb = __atomic_load_n(&b->cnid, __ATOMIC_RELAXED);
    return a->resource == b->resource
           && (ca != 0 && cb != 0 ? ca == cb : a->did == b->did);
}

/*!
 * @brief Whether a fork's listing or unlisting walks the list for writer gates
 *
 * @param[in] volume  volume of the fork, under the list's lock
 * @param[in] fp      the fork
 * @returns 1 where a reader acts on the gates and a writer is open, else 0
 */
static int walks_gates(const struct afp_volume *volume,
                       const struct afp_file_info *fp)
{
    return (volume->writebehind > 0
            || (volume->readahead > 0 && afp_server_is_apple(volume->server)))
           && (fp->writable
               || __atomic_load_n(&volume->writable_forks, __ATOMIC_RELAXED)
               > 0);
}

/*!
 * @brief Whether a record holds a fork: its open answered, its close not begun
 *
 * @param[in] p  the record, under the list's lock
 * @returns 1 for a fork number, 0 for fork 0
 */
static int holds_fork(const struct afp_file_info *p)
{
    return __atomic_load_n(&p->forkid, __ATOMIC_RELAXED) != 0;
}

/*!
 * @brief Set the writer gates a fork's listing makes
 *
 * A record with fork 0 sets no gate and takes none: it may name its file by
 * folder alone.
 *
 * @param[in,out] volume  volume of the fork, under the list's lock
 * @param[in,out] fp      the fork, listed or not
 */
static void set_gates(struct afp_volume *volume, struct afp_file_info *fp)
{
    afpc_point(AFPC_POINT_GATE_WALK, fp);

    for (struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (p == fp || !holds_fork(p) || !same_file(p, fp)) {
            continue;
        }

        if (fp->writable) {
            __atomic_store_n(&p->writer_gate, 1, __ATOMIC_RELEASE);
        }

        if (p->writable) {
            __atomic_store_n(&fp->writer_gate, 1, __ATOMIC_RELEASE);
        }
    }
}

/*!
 * @brief Clear the gates of a writer's file that no other writer holds
 *
 * @param[in,out] volume  volume of the fork, under the list's lock
 * @param[in]     fp      the writer, unlisted
 */
static void clear_gates(struct afp_volume *volume, struct afp_file_info *fp)
{
    afpc_point(AFPC_POINT_GATE_WALK, fp);

    for (struct afp_file_info *q = volume->open_forks; q;
            q = q->largelist_next) {
        int other = 0;

        if (!same_file(q, fp)) {
            continue;
        }

        for (const struct afp_file_info *p = volume->open_forks;
                p && !other; p = p->largelist_next) {
            other = p != q && p->writable && holds_fork(p) && same_file(p, q);
        }

        if (!other) {
            __atomic_store_n(&q->writer_gate, 0, __ATOMIC_RELEASE);
        }
    }
}

/*!
 * @brief Put a record at the head of the volume's list, counting a writer
 *
 * @param[in,out] volume  volume of the fork, under the list's lock
 * @param[in,out] fp      the record, not listed
 */
static void list_record(struct afp_volume *volume, struct afp_file_info *fp)
{
    fp->largelist_next = volume->open_forks;
    volume->open_forks = fp;

    if (fp->writable) {
        __atomic_add_fetch(&volume->writable_forks, 1, __ATOMIC_RELAXED);
    }
}

/*!
 * @brief Put an open fork on the volume's list, counting it if writable
 *
 * A reconnect into a new session between the open and this call missed the
 * record in forget_open_forks(), so it is left here without its fork.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in,out] fp      the fork's record
 * @returns 0, or -1 for a fork of a session that has ended
 */
int add_opened_fork(struct afp_volume * volume, struct afp_file_info * fp)
{
    pthread_mutex_lock(&volume->open_forks_mutex);

    if (__atomic_load_n(&fp->session, __ATOMIC_RELAXED)
            != afp_server_session_generation(volume->server)) {
        __atomic_store_n(&fp->forkid, 0, __ATOMIC_RELAXED);
        pthread_mutex_unlock(&volume->open_forks_mutex);
        return -1;
    }

    if (walks_gates(volume, fp)) {
        set_gates(volume, fp);
    }

    list_record(volume, fp);
    pthread_mutex_unlock(&volume->open_forks_mutex);
    return 0;
}

/*!
 * @brief Put a fork's record on the volume's list before its open is sent
 *
 * Its open goes tied to the session; fork_answered() sets its gates.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in,out] fp      the fork's record, not listed
 */
void list_opening_fork(struct afp_volume *volume, struct afp_file_info *fp)
{
    pthread_mutex_lock(&volume->open_forks_mutex);
    __atomic_store_n(&fp->forkid, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&fp->session,
                     afp_server_session_generation(volume->server),
                     __ATOMIC_RELAXED);
    list_record(volume, fp);
    pthread_mutex_unlock(&volume->open_forks_mutex);
}

/*!
 * @brief Take the answer of an open whose record was listed before its send
 *
 * The record keeps the reply's fork only while that session is still the
 * server's, else holds fork 0, as forget_open_forks() leaves its records.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in,out] fp      the fork's record, listed
 * @param[in]     rc      the open's answer, or the request's failure
 * @returns rc, or kFPMiscErr for a fork of a session that has ended
 */
int fork_answered(struct afp_volume *volume, struct afp_file_info *fp, int rc)
{
    pthread_mutex_lock(&volume->open_forks_mutex);

    if (rc == kFPNoErr && __atomic_load_n(&fp->session, __ATOMIC_RELAXED)
            != afp_server_session_generation(volume->server)) {
        rc = kFPMiscErr;
    }

    if (rc != kFPNoErr) {
        __atomic_store_n(&fp->forkid, 0, __ATOMIC_RELAXED);
    } else if (walks_gates(volume, fp)) {
        set_gates(volume, fp);
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return rc;
}

/*!
 * @brief Whether the volume lists a fork of a file, for a change's test
 *
 * An open not answered yet counts: its record is listed before its send.
 *
 * @param[in] volume  volume of the file
 * @param[in] cnid    its node ID, or 0
 * @param[in] t       its directory and names
 * @returns 1 for a fork of the file, 0 for none
 */
int fork_of_file(struct afp_volume *volume, unsigned int cnid,
                 const struct ml_target *t)
{
    int found = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (const struct afp_file_info *p = volume->open_forks; p && !found;
            p = p->largelist_next) {
        found = is_file(p, cnid, t);
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return found;
}

/*!
 * @brief Take a record off a list of the volume's, under its lock
 *
 * @param[in,out] list  the list's head
 * @param[in]     fp    the record
 * @returns 1 when the list held it, 0 otherwise
 */
static int unlink_record(struct afp_file_info **list,
                         const struct afp_file_info *fp)
{
    for (struct afp_file_info **link = list; *link;
            link = &(*link)->largelist_next) {
        if (*link == fp) {
            *link = fp->largelist_next;
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief Take a record off the volume's lists, under the list's lock
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the fork's record, if a list holds it
 */
static void unlist_fork(struct afp_volume *volume, struct afp_file_info *fp)
{
    if (unlink_record(&volume->open_forks, fp)) {
        if (fp->writable && walks_gates(volume, fp)) {
            clear_gates(volume, fp);
        }

        if (fp->writable) {
            __atomic_sub_fetch(&volume->writable_forks, 1, __ATOMIC_RELAXED);
        }
    } else {
        unlink_record(&volume->forgotten_forks, fp);
    }
}

/*!
 * @brief Take an open fork off the volume's list and its writable count
 *
 * A closing fork leaves by fork_closed(), which ends its hidden file.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the fork's record, if a list holds it
 */
void remove_opened_fork(struct afp_volume * volume, struct afp_file_info * fp)
{
    pthread_mutex_lock(&volume->open_forks_mutex);
    unlist_fork(volume, fp);
    pthread_mutex_unlock(&volume->open_forks_mutex);
}

/*!
 * @brief Give a fork's record a hidden file's mark, under the list's lock
 *
 * @param[in,out] volume  volume of the fork, which counts its marks
 * @param[in,out] p       the record
 * @param[in]     h       the hidden file's directory and names
 * @param[in]     cnid    the hidden file's node ID, or 0 for the record's
 */
static void mark_hidden(struct afp_volume *volume, struct afp_file_info *p,
                        const struct ml_target *h, unsigned int cnid)
{
    size_t len = strnlen(h->name, sizeof(p->hidden_name) - 1);
    size_t afp_len = strnlen(h->afp_name, sizeof(p->hidden_afp_name) - 1);

    if (p->hidden_did == 0) {
        __atomic_add_fetch(&volume->hidden_forks, 1, __ATOMIC_RELAXED);
    }

    p->hidden_did = h->did;
    p->hidden_cnid = cnid ? cnid : __atomic_load_n(&p->cnid, __ATOMIC_RELAXED);
    memcpy(p->hidden_name, h->name, len);
    p->hidden_name[len] = '\0';
    memcpy(p->hidden_afp_name, h->afp_name, afp_len);
    p->hidden_afp_name[afp_len] = '\0';
}

/*!
 * @brief Delete a name and let go the caller's write hold of open_lock
 *
 * Sent before the hold goes, the delete reaches the server ahead of a later
 * open; the hold waits for its answer where the server may reorder requests.
 *
 * @param[in,out] volume    the volume
 * @param[in]     did       the name's directory
 * @param[in]     afp_name  the name, in the wire form
 * @returns the delete's answer
 */
int delete_under_hold(struct afp_volume *volume, unsigned int did,
                      const char *afp_name)
{
    struct afp_call call;
    int rc = afp_delete_ask(volume, did, afp_name, &call);

    if (rc == 0 && !afp_server_runs_requests_in_order(volume->server)) {
        rc = afp_call_wait(&call);
        pthread_rwlock_unlock(&volume->open_lock);
    } else if (rc == 0) {
        pthread_rwlock_unlock(&volume->open_lock);
        rc = afp_call_wait(&call);
    } else {
        pthread_rwlock_unlock(&volume->open_lock);
    }

    return rc;
}

/*!
 * @brief Send a hidden file's FPDelete, for afp_send_again()
 *
 * @param[in] volume  volume of the file
 * @param[in] arg     the hidden file's struct ml_target
 * @returns afp_delete()'s result
 */
int send_delete(struct afp_volume *volume, void *arg)
{
    const struct ml_target *h = arg;
    return afp_delete(volume, h->did, h->afp_name);
}

/*!
 * @brief Take a hidden file's delete's answer
 *
 * kFPObjectNotFound logs nothing: another record of the file deleted it.
 *
 * @param[in,out] volume  volume of the file
 * @param[in]     h       the hidden file's directory and names
 * @param[in]     rc      the delete's answer, its request's failure, or
 *                        AFP_NEVER_LEFT for one not sent, which goes here
 */
void fork_hidden_deleted(struct afp_volume *volume, const struct ml_target *h,
                         int rc)
{
    if (afpc_dsi_unanswered(rc)) {
        rc = afp_send_again(volume, send_delete, (void *) h); //NOSONAR c:S859: send_delete() only reads the target
    }

    dir_cache_remove(volume, h->did, h->name);

    if (rc != kFPNoErr && rc != kFPObjectNotFound) {
        log_for_client(NULL, AFPFSD, LOG_INFO,
                       "Volume %s: hidden file %s in folder %u left on the "
                       "server: its delete answered %d",
                       volume->volume_name_printable, h->name, h->did, rc);
    }
}

/*!
 * @brief Take a fork's record off the list for good, and end its hidden file
 *
 * The file's other listed forks take its mark; with none, the file is deleted.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in,out] fp      the fork's record, its fork closed or never given
 */
void fork_closed(struct afp_volume *volume, struct afp_file_info *fp)
{
    struct ml_target hidden;
    unsigned int cnid;
    int others = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);
    unlist_fork(volume, fp);

    if (fp->hidden_did == 0) {
        pthread_mutex_unlock(&volume->open_forks_mutex);
        return;
    }

    __atomic_sub_fetch(&volume->hidden_forks, 1, __ATOMIC_RELAXED);
    hidden.did = fp->hidden_did;
    fp->hidden_did = 0;
    snprintf(hidden.name, sizeof(hidden.name), "%s", fp->hidden_name);
    snprintf(hidden.afp_name, sizeof(hidden.afp_name), "%s",
             fp->hidden_afp_name);
    /* The mark's file, which an open's reply of another file left. */
    cnid = fp->hidden_cnid;
    fp->hidden_cnid = 0;
    pthread_mutex_unlock(&volume->open_forks_mutex);
    /* The order is open_lock, then the list's lock: the walk takes both. */
    pthread_rwlock_wrlock(&volume->open_lock);
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (is_file(p, cnid, &hidden)) {
            others = 1;

            if (p->hidden_did == 0) {
                mark_hidden(volume, p, &hidden, cnid);
            }
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);

    if (others) {
        pthread_rwlock_unlock(&volume->open_lock);
        return;
    }

    fork_hidden_deleted(volume, &hidden,
                        delete_under_hold(volume, hidden.did, hidden.afp_name));
}

/*!
 * @brief Flush the file's other written forks of fp's kind with FPFlushFork
 *
 * Runs before a read for Apple servers, Time Capsule included, while a
 * writable fork is open; a fork whose flush fails is dirty again.
 *
 * @param[in] volume  volume of the file
 * @param[in] fp      the fork about to be read
 */
void flush_dirty_forks_for_file(struct afp_volume * volume,
                                struct afp_file_info * fp)
{
    struct dirty_fork_record *records = NULL;
    struct ml_target t;
    unsigned int cnid;
    size_t count = 0;
    size_t capacity = 0;

    if (!volume || !fp) {
        return;
    }

    /* Only a writable fork can be dirty. */
    if (__atomic_load_n(&volume->writable_forks, __ATOMIC_RELAXED) == 0) {
        return;
    }

    pthread_mutex_lock(&volume->open_forks_mutex);
    cnid = fork_file(fp, &t);

    for (struct afp_file_info *p = volume->open_forks; p; p = p->largelist_next) {
        struct dirty_fork_record *new_records;
        size_t new_capacity;

        if (p == fp || !p->writable || p->resource != fp->resource
                || !is_file(p, cnid, &t)
                || !__atomic_exchange_n(&p->dirty, 0, __ATOMIC_RELAXED)) {
            continue;
        }

        if (count == capacity) {
            new_capacity = capacity ? capacity * 2 : 4;
            new_records = realloc(records,
                                  new_capacity * sizeof(*records));

            if (!new_records) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "flush_dirty_forks_for_file: out of memory");
                __atomic_store_n(&p->dirty, 1, __ATOMIC_RELAXED);
                continue;
            }

            records = new_records;
            capacity = new_capacity;
        }

        records[count].forkid = __atomic_load_n(&p->forkid, __ATOMIC_RELAXED);
        records[count].session = __atomic_load_n(&p->session,
                                                 __ATOMIC_RELAXED);
        records[count].resource = p->resource;
        count++;
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);

    for (size_t i = 0; i < count; i++) {
        int rc = afp_flushfork(volume,
                               afpc_dsi_fork(volume->server,
                                             records[i].session,
                                             records[i].forkid), 0);
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "flush_dirty_forks_for_file: flushed dirty fork %u with rc=%d",
                       records[i].forkid, rc);

        if (rc != kFPNoErr) {
            log_for_client(NULL, AFPFSD, LOG_DEBUG,
                           "flush_dirty_forks_for_file: FPFlushFork(%u) returned %d",
                           records[i].forkid, rc);
            pthread_mutex_lock(&volume->open_forks_mutex);

            /* The fork's number and session find it, as a rename may have
             * given it another name since. */
            for (struct afp_file_info *p = volume->open_forks;
                    p; p = p->largelist_next) {
                if (__atomic_load_n(&p->forkid, __ATOMIC_RELAXED)
                        == records[i].forkid
                        && __atomic_load_n(&p->session, __ATOMIC_RELAXED)
                        == records[i].session
                        && p->resource == records[i].resource) {
                    __atomic_store_n(&p->dirty, 1, __ATOMIC_RELAXED);
                    break;
                }
            }

            pthread_mutex_unlock(&volume->open_forks_mutex);
        }
    }

    free(records);
}

/*!
 * @brief Test whether another open fork of the client is fp's file
 *
 * @param[in] volume  volume of the file
 * @param[in] fp      the open fork
 * @param[in] writer  1 to count only a fork of fp's kind open for writing
 * @returns 1 when another record on the volume's open-fork list is the
 *          file's, 0 otherwise
 */
static int fork_of_file_open(struct afp_volume * volume,
                             struct afp_file_info * fp, int writer)
{
    struct ml_target t;
    unsigned int cnid;
    int found = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);
    cnid = fork_file(fp, &t);

    for (struct afp_file_info *p = volume->open_forks;
            p; p = p->largelist_next) {
        if (p != fp && is_file(p, cnid, &t)
                && (!writer || (p->writable && p->resource == fp->resource))) {
            found = 1;
            break;
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return found;
}

/*!
 * @brief Test whether another open fork of the client names fp's file
 *
 * @param[in] volume  volume of the file
 * @param[in] fp      the open fork
 * @returns 1 when another record on the volume's open-fork list names the
 *          file, 0 otherwise
 */
int other_fork_open(struct afp_volume * volume, struct afp_file_info * fp)
{
    return fork_of_file_open(volume, fp, 0);
}

/*!
 * @brief Test whether another fork of fp's file and kind is open for writing
 *
 * Such a fork is the one that can hold a deny-write mode.
 *
 * @param[in] volume  volume of the file
 * @param[in] fp      the fork
 * @returns 1 when another record on the volume's open-fork list is such a
 *          fork, 0 otherwise
 */
int other_writer_open(struct afp_volume * volume, struct afp_file_info * fp)
{
    return fork_of_file_open(volume, fp, 1);
}

/*!
 * @brief Whether a record is on a list of the volume's that the unmount frees
 *
 * @param[in] volume  the volume
 * @param[in] fp      the record
 * @returns 1 for an open fork's record and for one a new session left
 *          without its fork, 0 otherwise
 */
int fork_is_listed(struct afp_volume *volume,
                   const struct afp_file_info *fp)
{
    int listed = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (const struct afp_file_info *p = volume->open_forks; p && !listed;
            p = p->largelist_next) {
        listed = p == fp;
    }

    for (const struct afp_file_info *p = volume->forgotten_forks;
            p && !listed; p = p->largelist_next) {
        listed = p == fp;
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return listed;
}

/*!
 * @brief Forget the volume's forks as a reconnect starts a new session
 *
 * The new session may give their numbers to other files. A record left
 * without its fork fails I/O with EIO until its close or the unmount frees it.
 *
 * @param[in,out] volume  the volume
 */
void forget_open_forks(struct afp_volume * volume)
{
    struct afp_file_info *next;
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (struct afp_file_info *p = volume->open_forks; p; p = next) {
        next = p->largelist_next;
        p->largelist_next = volume->forgotten_forks;
        volume->forgotten_forks = p;
        /* Request threads read the number without the list's lock, and a
         * close that finds none frees the record: the store comes last. */
        __atomic_store_n(&p->forkid, 0, __ATOMIC_RELEASE);
    }

    volume->open_forks = NULL;
    __atomic_store_n(&volume->writable_forks, 0, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&volume->open_forks_mutex);
}

/*!
 * @brief Forget the closes kept for a session a reconnect has replaced
 *
 * @param[in,out] server  the server
 */
void forget_unclosed_forks(struct afp_server *server)
{
    pthread_mutex_lock(&server->unclosed_forks_mutex);
    free(server->unclosed_forks);
    server->unclosed_forks = NULL;
    server->num_unclosed_forks = 0;
    pthread_mutex_unlock(&server->unclosed_forks_mutex);
}

/*!
 * @brief An open fork's number, tying the thread's next request to its session
 *
 * @param[in] volume  volume of the fork
 * @param[in] fp      the fork's record
 * @returns the fork's number
 */
unsigned short fork_number(const struct afp_volume *volume,
                           const struct afp_file_info *fp)
{
    return afpc_dsi_fork(volume->server,
                         __atomic_load_n(&fp->session, __ATOMIC_RELAXED),
                         __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED));
}

/*!
 * @brief Keep a fork whose close never left, unless its session has ended
 *
 * @param[in,out] server   server of the fork's session
 * @param[in]     forkid   the fork's number
 * @param[in]     session  the session generation that gave it
 */
static void keep_unclosed_fork(struct afp_server *server,
                               unsigned short forkid, unsigned int session)
{
    struct afp_unclosed_fork *forks;
    pthread_mutex_lock(&server->unclosed_forks_mutex);

    if (session == afp_server_session_generation(server)) {
        forks = realloc(server->unclosed_forks,
                        (server->num_unclosed_forks + 1) * sizeof(*forks));

        if (forks) {
            forks[server->num_unclosed_forks].forkid = forkid;
            forks[server->num_unclosed_forks].session = session;
            server->unclosed_forks = forks;
            server->num_unclosed_forks++;
        }
    }

    pthread_mutex_unlock(&server->unclosed_forks_mutex);
}

/*!
 * @brief Close the forks whose close never left, each in its session
 *
 * A close that again does not leave keeps its fork and the ones after it,
 * as the session is still away; none reconnects or waits beside a reconnect.
 *
 * @param[in,out] server  the server
 */
void close_unclosed_forks(struct afp_server *server)
{
    struct afp_unclosed_fork *forks;
    unsigned int count;
    int away = 0;
    pthread_mutex_lock(&server->unclosed_forks_mutex);
    forks = server->unclosed_forks;
    count = server->num_unclosed_forks;
    server->unclosed_forks = NULL;
    server->num_unclosed_forks = 0;
    pthread_mutex_unlock(&server->unclosed_forks_mutex);

    for (unsigned int i = 0; i < count; i++) {
        if (!away) {
            int rc = afp_closefork(server,
                                   afpc_dsi_fork(server, forks[i].session,
                                                 forks[i].forkid),
                                   DSI_SEND_NO_RECONNECT);
            away = rc == AFP_NEVER_LEFT;
        }

        if (away) {
            keep_unclosed_fork(server, forks[i].forkid, forks[i].session);
        }
    }

    free(forks);
}

/*!
 * @brief Keep a fork whose close never left, for a reconnect to close
 *
 * @param[in,out] server   server of the fork's session
 * @param[in]     session  the session generation that gave the fork
 * @param[in]     forkid   the fork's number
 */
void close_fork_unsent(struct afp_server *server, unsigned int session,
                       unsigned short forkid)
{
    keep_unclosed_fork(server, forkid, session);

    /* A reconnect that ended meanwhile missed this fork. */
    if (!afp_server_reconnect_is_in_progress(server)
            && __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
            == SERVER_STATE_CONNECTED) {
        close_unclosed_forks(server);
    }
}

/*!
 * @brief Close an open fork, keeping it for later if the close never leaves
 *
 * An unsent close leaves the fork open in a session a reconnect may continue;
 * an unanswered one may have closed it and freed its number, so is not kept.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in,out] fp      the fork's record
 * @param[in]     flags   the close's DSI_SEND_* flags
 * @returns afp_closefork()'s result
 */
int close_fork(struct afp_volume *volume, struct afp_file_info *fp,
               unsigned char flags)
{
    struct afp_server *server = volume->server;
    unsigned int session;
    unsigned short forkid;
    int rc;
    pthread_mutex_lock(&volume->open_forks_mutex);
    session = __atomic_load_n(&fp->session, __ATOMIC_RELAXED);
    forkid = __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED);
    __atomic_store_n(&fp->forkid, 0, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&volume->open_forks_mutex);
    rc = afp_closefork(server, afpc_dsi_fork(server, session, forkid), flags);

    if (rc == AFP_NEVER_LEFT) {
        close_fork_unsent(server, session, forkid);
    }

    return rc;
}

/*!
 * @brief Give an open fork's record the directory and names of a resolved path
 *
 * @param[out] fp  the record
 * @param[in]  t   the resolved path
 */
void fork_now_named(struct afp_file_info *fp, const struct ml_target *t)
{
    fp->did = t->did;
    snprintf(fp->name, sizeof(fp->name), "%s", t->name);
    snprintf(fp->basename, sizeof(fp->basename), "%s", t->afp_name);
}

/*!
 * @brief Copy an open fork's directory, names and node ID
 *
 * A rename or a swap rewrites them under the list's lock, so every
 * reader of a listed fork copies them here.
 *
 * @param[in]  volume  volume of the fork
 * @param[in]  fp      the open fork
 * @param[out] t       its directory and names
 * @returns the node ID its record holds, or 0
 */
unsigned int fork_names(struct afp_volume *volume,
                        const struct afp_file_info *fp, struct ml_target *t)
{
    unsigned int cnid;
    pthread_mutex_lock(&volume->open_forks_mutex);
    cnid = fork_file(fp, t);
    pthread_mutex_unlock(&volume->open_forks_mutex);
    return cnid;
}

/*!
 * @brief Copy an open data fork of a node ID that holds a fork number
 *
 * An unanswered open or a begun close holds fork 0. A close begun after the
 * copy can still reach the server before the request that uses it.
 *
 * @param[in]  volume   the volume
 * @param[in]  cnid     the node ID
 * @param[out] forkid   receives the fork's number
 * @param[out] session  receives the session generation that gave it
 * @param[out] t        receives its directory and names
 * @returns 1 for a fork copied, 0 where the list holds none
 */
int fork_of_node(struct afp_volume *volume, unsigned int cnid,
                 unsigned short *forkid, unsigned int *session,
                 struct ml_target *t)
{
    int found = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (const struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        unsigned short id = __atomic_load_n(&p->forkid, __ATOMIC_RELAXED);

        if (id != 0 && __atomic_load_n(&p->cnid, __ATOMIC_RELAXED) == cnid
                && p->resource != AFP_META_RESOURCE) {
            *forkid = id;
            *session = __atomic_load_n(&p->session, __ATOMIC_RELAXED);
            fork_file(p, t);
            found = 1;
            break;
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return found;
}

/*!
 * @brief Take a write-behind entry for a fork, keyed as the fork list holds it
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the fork, whose send turn the caller holds and which
 *                        holds no entry
 * @returns the entry, or NULL where every entry is taken or the make fails
 */
struct afp_behind *fork_behind_take(struct afp_volume *volume,
                                    struct afp_file_info *fp)
{
    struct afp_behind *e;
    pthread_mutex_lock(&volume->open_forks_mutex);
    e = rings_behind_take(volume->server, fp, rings_name_hash(fp->name));
    pthread_mutex_unlock(&volume->open_forks_mutex);

    if (e) {
        e->volume = volume;
    }

    return e;
}

/*!
 * @brief Initialize a volume's open lock, writers ahead of new readers
 *
 * glibc's default lets readers pass a waiting writer, which opens would
 * starve; the preference is safe as no reader holds the lock twice.
 *
 * @param[out] lock  the lock
 */
void afp_open_lock_init(pthread_rwlock_t *lock)
{
    pthread_rwlockattr_t attr;
    pthread_rwlockattr_init(&attr);
#ifdef __GLIBC__
    pthread_rwlockattr_setkind_np(&attr,
                                  PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
#endif
    pthread_rwlock_init(lock, &attr);
    pthread_rwlockattr_destroy(&attr);
}

/*!
 * @brief Carry a renamed file's open forks to its new directory and name
 *
 * The caller holds the volume's open lock for writing from before its
 * request, so every fork opened before the rename is listed.
 *
 * @param[in,out] volume  volume of the file
 * @param[in]     from    the directory and name the forks' records hold
 * @param[in]     to      the directory and name the file has
 * @param[in]     cnid    the file's node ID the cache held, or 0
 * @param[in]     marks   1 where to is a hidden name, which each fork's
 *                        record takes as its mark for the last close's delete
 * @returns the records renamed
 */
unsigned int rename_opened_forks(struct afp_volume *volume,
                                 const struct ml_target *from,
                                 const struct ml_target *to,
                                 unsigned int cnid, int marks)
{
    uint64_t hash = rings_name_hash(to->name);
    unsigned int renamed = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (is_file(p, cnid, from)) {
            fork_now_named(p, to);

            if (marks) {
                mark_hidden(volume, p, to, cnid);
            }

            rings_behind_rewrite(volume->server, p, &hash);
            renamed++;
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return renamed;
}

/*!
 * @brief Whether any record, open or forgotten, marks a node ID's hidden file
 *
 * @param[in] volume  the volume
 * @param[in] cnid    the node ID
 * @returns 1 where a change has hidden the file, 0 otherwise
 */
int fork_node_hidden(struct afp_volume *volume, unsigned int cnid)
{
    const struct afp_file_info *lists[2];
    int hidden = 0;

    /* Nearly always: no record is marked, and every getattr asks. */
    if (__atomic_load_n(&volume->hidden_forks, __ATOMIC_RELAXED) == 0) {
        return 0;
    }

    pthread_mutex_lock(&volume->open_forks_mutex);
    lists[0] = volume->open_forks;
    lists[1] = volume->forgotten_forks;

    for (int i = 0; i < 2 && !hidden; i++) {
        for (const struct afp_file_info *p = lists[i]; p && !hidden;
                p = p->largelist_next) {
            hidden = p->hidden_did != 0 && p->hidden_cnid == cnid;
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return hidden;
}

/*!
 * @brief Drain a volume's forks that write behind, open or forgotten
 *
 * @param[in,out] volume  the volume
 * @param[in]     text    the log's words for a fork left holding bytes, or NULL
 * @param[out]    failed  receives the forks found failed
 * @returns the forks left holding bytes, or -EIO for no memory
 */
int forklist_drain_volume(struct afp_volume *volume, const char *text,
                          int *failed)
{
    struct afp_file_info *stack[64];
    struct afp_file_info **forks = stack;
    struct afp_file_info *lists[2];
    unsigned int n = 0;
    int held;
    *failed = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);
    lists[0] = volume->open_forks;
    lists[1] = volume->forgotten_forks;

    for (int i = 0; i < 2; i++) {
        for (const struct afp_file_info *p = lists[i]; p;
                p = p->largelist_next) {
            n += p->writes_behind;
        }
    }

    if (n > sizeof(stack) / sizeof(stack[0])) {
        forks = afpc_point(AFPC_POINT_DRAIN_ALLOC, volume) ? NULL
                : calloc(n, sizeof(*forks));
    }

    if (!forks) {
        pthread_mutex_unlock(&volume->open_forks_mutex);
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "Volume %s: no memory to drain %u forks that write "
                       "behind", volume->volume_name_printable, n);
        return -EIO;
    }

    n = 0;

    for (int i = 0; i < 2; i++) {
        for (struct afp_file_info *p = lists[i]; p; p = p->largelist_next) {
            if (p->writes_behind) {
                fork_record_get(p);
                forks[n++] = p;
            }
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    held = behind_drain_volume(forks, n, text, failed);

    if (forks != stack) {
        free(forks);
    }

    return held;
}

/*!
 * @brief Delete, once each, the hidden files a list's records mark
 *
 * @param[in,out] volume  the volume, its lists taken
 * @param[in]     lists   the records' lists
 * @param[in]     count   how many lists
 */
static void delete_marked(struct afp_volume *volume,
                          struct afp_file_info *const *lists,
                          unsigned int count)
{
    for (unsigned int i = 0; i < count; i++) {
        for (const struct afp_file_info *p = lists[i]; p;
                p = p->largelist_next) {
            struct ml_target h;
            int done = 0;

            if (p->hidden_did == 0) {
                continue;
            }

            /* A mark an earlier record carries was deleted with it. */
            for (unsigned int j = 0; j <= i && !done; j++) {
                for (const struct afp_file_info *q = lists[j];
                        q && q != p && !done; q = q->largelist_next) {
                    done = q->hidden_did == p->hidden_did
                           && strcmp(q->hidden_name, p->hidden_name) == 0;
                }
            }

            if (done) {
                continue;
            }

            h.did = p->hidden_did;
            snprintf(h.name, sizeof(h.name), "%s", p->hidden_name);
            snprintf(h.afp_name, sizeof(h.afp_name), "%s", p->hidden_afp_name);
            fork_hidden_deleted(volume, &h,
                                afp_delete(volume, h.did, h.afp_name));
        }
    }
}

/*!
 * @brief Free every fork record of the volume at unmount, closing the open ones
 *
 * Taking the lists whole first frees every record even if a close reconnects;
 * an unsent close keeps its fork, as the session may outlive the volume.
 *
 * @param[in,out] volume  volume to unmount
 * @returns the records whose free's steps found a failure or let bytes go
 */
int remove_fork_list(struct afp_volume * volume)
{
    struct afp_file_info *lists[2];
    struct afp_file_info *next;
    int gated;
    int lost = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);
    lists[0] = volume->open_forks;
    volume->open_forks = NULL;
    lists[1] = volume->forgotten_forks;
    volume->forgotten_forks = NULL;
    __atomic_store_n(&volume->writable_forks, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&volume->hidden_forks, 0, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&volume->open_forks_mutex);
    close_unclosed_forks(volume->server);

    /* At unmount, the kernel drops the releases it has not sent. */
    for (struct afp_file_info *p = lists[0]; p; p = p->largelist_next) {
        lost += ml_free_steps(p, 0, &gated) != 0;
        ml_close_flush(volume, p, 0);
        close_fork(volume, p, 0);
    }

    for (struct afp_file_info *p = lists[1]; p; p = p->largelist_next) {
        lost += ml_free_steps(p, 0, &gated) != 0;
    }

    delete_marked(volume, lists, 2);

    for (int i = 0; i < 2; i++) {
        for (struct afp_file_info *p = lists[i]; p; p = next) {
            next = p->largelist_next;
            fork_record_put(p);
        }
    }

    return lost;
}
