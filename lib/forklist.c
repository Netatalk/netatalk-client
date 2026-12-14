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
 * Southbound: the protocol and DSI layers, send turn and rings.
 */

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <string.h>

#include "afp_internal.h"
#include "behind.h"
#include "forklist.h"
#include "midlevel.h"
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
 * @brief Test whether an open fork is a file a rename or an exchange names
 *
 * A node ID matches under any spelling; without one on either side the
 * directory and name decide, as a fork must match no other file.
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
 * @brief Make a fork's record, holding the caller's reference
 *
 * @returns the zeroed record with its send turn and read-ahead lock, or NULL
 *          without memory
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
 * A fork with no node ID is the file of every fork of its kind in its
 * directory.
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
 * @brief Whether a listing or an unlisting of a fork walks the list for the
 *        "another writer" gates
 *
 * @param[in] volume  volume of the fork, under the list's lock
 * @param[in] fp      the fork
 * @returns 1 where a reader acts on the gates: a mount that writes behind or
 *          reads ahead on an Apple server, the fork or another writable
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
 * @brief Set the "another writer" gates a fork's listing makes: of the file's
 *        other forks where it writes, and its own beside another writer
 *
 * @param[in,out] volume  volume of the fork, under the list's lock
 * @param[in,out] fp      the fork, not yet listed
 */
static void set_gates(struct afp_volume *volume, struct afp_file_info *fp)
{
    afpc_point(AFPC_POINT_GATE_WALK, fp);

    for (struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (!same_file(p, fp)) {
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
 * @brief Clear, at a writer's unlisting, the gate of each other fork of its
 *        file that no writer other than itself still shares the file with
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
            other = p != q && p->writable && same_file(p, q);
        }

        if (!other) {
            __atomic_store_n(&q->writer_gate, 0, __ATOMIC_RELEASE);
        }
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

    fp->largelist_next = volume->open_forks;
    volume->open_forks = fp;

    if (fp->writable) {
        __atomic_add_fetch(&volume->writable_forks, 1, __ATOMIC_RELAXED);
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
    return 0;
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
 * @brief Take an open fork off the volume's list and its writable count
 *
 * A record a new session left without its fork leaves its own list.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the fork's record, if a list holds it
 */
void remove_opened_fork(struct afp_volume * volume, struct afp_file_info * fp)
{
    pthread_mutex_lock(&volume->open_forks_mutex);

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

    pthread_mutex_unlock(&volume->open_forks_mutex);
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

    for (struct afp_file_info *p = volume->open_forks; p; p = p->largelist_next) {
        struct dirty_fork_record *new_records;
        size_t new_capacity;

        if (p == fp || !p->writable || p->resource != fp->resource
                || !names_file(p, fp->did, fp->basename)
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
 * @brief Test whether another open fork of the client names fp's file
 *
 * @param[in] volume  volume of the file
 * @param[in] fp      the open fork
 * @param[in] writer  1 to count only a fork of fp's kind open for writing
 * @returns 1 when another record on the volume's open-fork list names the
 *          file, 0 otherwise
 */
static int fork_of_file_open(struct afp_volume * volume,
                             struct afp_file_info * fp, int writer)
{
    int found = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (struct afp_file_info *p = volume->open_forks;
            p; p = p->largelist_next) {
        if (p != fp && names_file(p, fp->did, fp->basename)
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
 * @brief Whether a record is on one of a volume's lists, whose records the
 *        unmount frees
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
 * without its fork fails reads and writes with EIO, and stays the volume's
 * until its close or the unmount frees it.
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
 * @brief Close an open fork, keeping it for later if the close never leaves
 *
 * An unsent close leaves the fork open in a session a reconnect may continue;
 * an unanswered one may have closed it and freed its number, so is not kept.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the fork's record
 * @param[in]     flags   the close's DSI_SEND_* flags
 * @returns afp_closefork()'s result
 */
int close_fork(struct afp_volume *volume, const struct afp_file_info *fp,
               unsigned char flags)
{
    struct afp_server *server = volume->server;
    unsigned int session = __atomic_load_n(&fp->session, __ATOMIC_RELAXED);
    unsigned short forkid = __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED);
    int rc = afp_closefork(server, afpc_dsi_fork(server, session, forkid),
                           flags);

    if (rc == AFP_NEVER_LEFT) {
        keep_unclosed_fork(server, forkid, session);

        /* A reconnect that ended meanwhile missed this fork. */
        if (!afp_server_reconnect_is_in_progress(server)
                && __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
                == SERVER_STATE_CONNECTED) {
            close_unclosed_forks(server);
        }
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
 * A rename or an exchange rewrites them under the list's lock, so every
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
    t->did = fp->did;
    snprintf(t->name, sizeof(t->name), "%s", fp->name);
    snprintf(t->afp_name, sizeof(t->afp_name), "%s", fp->basename);
    cnid = __atomic_load_n(&fp->cnid, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&volume->open_forks_mutex);
    return cnid;
}

/*!
 * @brief Take a write-behind entry for an open fork, keyed by its node ID,
 *        directory and name as the list holds them
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the fork, whose send turn the caller holds and which
 *                        holds no entry
 * @returns the entry, or NULL where the server's write-behind ring has none
 *          free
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
 */
void rename_opened_forks(struct afp_volume *volume,
                         const struct ml_target *from,
                         const struct ml_target *to, unsigned int cnid)
{
    uint64_t hash = rings_name_hash(to->name);
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (is_file(p, cnid, from)) {
            fork_now_named(p, to);
            rings_behind_rewrite(volume->server, p, &hash);
        }
    }

    pthread_mutex_unlock(&volume->open_forks_mutex);
}

/*!
 * @brief Carry an exchange of two files into their open forks, and close
 *        both files' windows
 *
 * A done exchange swaps the forks' names, and on Netatalk a moved fork takes
 * its new name's node ID, elsewhere none. The caller write-locks open_lock.
 *
 * @param[in,out] volume  volume of the files
 * @param[in]     a       one file's directory and name
 * @param[in]     b       the other's
 * @param[in]     done    1 when the server answered that it swapped them
 * @param[in]     cnid_a  a's node ID, or 0
 * @param[in]     cnid_b  b's node ID, or 0
 */
void exchange_opened_forks(struct afp_volume *volume,
                           const struct ml_target *a,
                           const struct ml_target *b, int done,
                           unsigned int cnid_a, unsigned int cnid_b)
{
    uint64_t hash_a = rings_name_hash(a->name);
    uint64_t hash_b = rings_name_hash(b->name);
    int swap = done
               && volume->server->server_type == AFPC_SERVER_TYPE_NETATALK;
    uint64_t closed[AFP_WINDOW_SET_WORDS] = { 0 };
    pthread_mutex_lock(&volume->open_forks_mutex);

    for (struct afp_file_info *p = volume->open_forks; p;
            p = p->largelist_next) {
        if (is_file(p, cnid_a, a)) {
            if (done) {
                fork_now_named(p, b);
            }

            __atomic_store_n(&p->cnid, swap ? cnid_b : 0, __ATOMIC_RELAXED);
            rings_behind_rewrite(volume->server, p, done ? &hash_b : NULL);
        } else if (is_file(p, cnid_b, b)) {
            if (done) {
                fork_now_named(p, a);
            }

            __atomic_store_n(&p->cnid, swap ? cnid_a : 0, __ATOMIC_RELAXED);
            rings_behind_rewrite(volume->server, p, done ? &hash_a : NULL);
        }
    }

    rings_exchange_windows(volume->server, cnid_a, cnid_b, swap, closed);
    pthread_mutex_unlock(&volume->open_forks_mutex);
    rings_queue_closed(volume->server, closed);
}

/*!
 * @brief Drain every fork of a volume that writes behind, open or one a new
 *        session left without its fork
 *
 * The references are taken in one hold of the list's lock, past 64 into an
 * array made in that hold.
 *
 * @param[in,out] volume  the volume
 * @param[in]     text    the log's words for a fork left holding bytes, or
 *                        NULL for no line
 * @param[out]    failed  receives the forks found failed
 * @returns the forks left holding bytes, or -EIO where the references could
 *          not be taken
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
 * @brief Close and free every fork still open on the volume, and free the
 *        records a new session left without their fork, at unmount
 *
 * Taking the lists whole first frees every record even if a close reconnects;
 * an unsent close keeps its fork, as the session may outlive the volume.
 *
 * @param[in,out] volume  volume to unmount
 * @returns the records whose free's steps found a failure or let bytes go
 */
int remove_fork_list(struct afp_volume * volume)
{
    struct afp_file_info *p, *forgotten, *next;
    int gated;
    int lost = 0;
    pthread_mutex_lock(&volume->open_forks_mutex);
    p = volume->open_forks;
    volume->open_forks = NULL;
    forgotten = volume->forgotten_forks;
    volume->forgotten_forks = NULL;
    __atomic_store_n(&volume->writable_forks, 0, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&volume->open_forks_mutex);
    close_unclosed_forks(volume->server);

    /* At unmount, the kernel drops the releases it has not sent. */
    for (; p; p = next) {
        next = p->largelist_next;
        lost += ml_free_steps(p, 0, &gated) != 0;
        ml_close_flush(volume, p, 0);
        close_fork(volume, p, 0);
        fork_record_put(p);
    }

    for (; forgotten; forgotten = next) {
        next = forgotten->largelist_next;
        lost += ml_free_steps(forgotten, 0, &gated) != 0;
        fork_record_put(forgotten);
    }

    return lost;
}
