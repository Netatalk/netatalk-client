/*
 * test_asks.c: the mid level's asks, answered by their finish at their reply
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of the mid level's asks: statfs, lookups, getattrs and
 *        extended attributes, answered at their reply or on the worker
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/did.h"
#include "lib/forklist.h"
#include "lib/lowlevel.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "lib/xattr.h"
#include "path_forms.h"
#include "tap.h"

/* The file the cases ask about, in the root */
#define FILE_NODE 40

#ifdef __APPLE__
#define LISTED "k"
#else
#define LISTED "user.k"
#endif

/*! @brief What a case's finish saw */
struct finished {
    pthread_mutex_t lock;
    pthread_cond_t ran;
    unsigned int runs;
    pthread_t thread;   /*!< the thread the finish ran on */
};

/* The cache's clock, which a case moves past a record's life */
static time_t case_now = 1000;

/*!
 * @brief The cases' clock
 *
 * @returns case_now
 */
static time_t case_clock(void)
{
    return case_now;
}

/*!
 * @brief Swallow the library's log lines, which would land in the TAP stream
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  unused
 * @param[in] message   unused
 */
static void quiet_log(void *priv, enum logtypes logtype, int loglevel,
                      const char *message)
{
    (void) priv;
    (void) logtype;
    (void) loglevel;
    (void) message;
}

static struct libafpclient quiet_client = {
    .log_for_client = quiet_log,
};

/*!
 * @brief Make a finish's record
 *
 * @param[out] f  the record
 */
static void finished_init(struct finished *f)
{
    memset(f, 0, sizeof(*f));
    pthread_mutex_init(&f->lock, NULL);
    pthread_cond_init(&f->ran, NULL);
}

/*!
 * @brief The finish: count the run and its thread
 *
 * @param[in,out] owner  the struct finished
 */
static void record_finish(void *owner)
{
    struct finished *f = owner;
    pthread_mutex_lock(&f->lock);
    f->runs++;
    f->thread = pthread_self();
    pthread_cond_broadcast(&f->ran);
    pthread_mutex_unlock(&f->lock);
}

/*!
 * @brief Wait for a finish's run, at most the fake server's dead wait
 *
 * @param[in,out] f  the record
 * @returns the runs so far
 */
static unsigned int await_finish(struct finished *f)
{
    struct timespec until;
    unsigned int runs;
    int waited = 0;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&f->lock);

    while (f->runs == 0 && waited == 0) {
        waited = pthread_cond_timedwait(&f->ran, &f->lock, &until);
    }

    runs = f->runs;
    pthread_mutex_unlock(&f->lock);
    return runs;
}

/*!
 * @brief The runs of a finish so far
 *
 * @param[in,out] f  the record
 * @returns them
 */
static unsigned int finish_runs(struct finished *f)
{
    unsigned int runs;
    pthread_mutex_lock(&f->lock);
    runs = f->runs;
    pthread_mutex_unlock(&f->lock);
    return runs;
}

/*!
 * @brief Whether a finish ran once at its reply, on the loop's thread
 *
 * @param[in,out] f  the record
 * @returns 1 when it did
 */
static int ran_at_the_reply(struct finished *f)
{
    return await_finish(f) == 1 && !pthread_equal(f->thread, pthread_self());
}

/*!
 * @brief Start a fake server of the table, its root holding the file "x"
 *
 * @param[in,out] fake  the fake server, zeroed with the case's knobs set
 * @returns 0, or -1 when the server cannot start
 */
static int asks_start(struct afp_fake_server *fake)
{
    fake->file_params = 1;
    fake->table = 1;
    fake->objects[0].did = AFP_ROOT_DID;
    snprintf(fake->objects[0].name, sizeof(fake->objects[0].name), "x");
    fake->objects[0].cnid = FILE_NODE;
    case_now = 1000;

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    fake->server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake->volume.attributes |= kSupportsUTF8Names | kSupportsFileIDs
                               | kSupportsExtAttrs;
    fake->volume.mapping = AFP_MAPPING_COMMON;
    fake->volume.cache.clock = case_clock;
    fake->volume.cache.wall = case_clock;
    return 0;
}

/*!
 * @brief Read the file's attributes by its path, which stores its record
 *
 * @param[in,out] fake  the fake server, started
 * @returns 0, or a negative errno
 */
static int store_record(struct afp_fake_server *fake)
{
    struct stat st;
    return getattr_path(&fake->volume, "/x", &st);
}

/*!
 * @brief A statfs's ask finds the reply's byte counts in its record, and
 *        leaves the volume's own figures as they were
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_statfs_answered_at_its_reply(void)
{
    struct afp_fake_server fake;
    struct statvfs before;
    struct statvfs st;
    struct finished f;
    struct ml_ask a;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume_free = 3ULL << 30;
    fake.volume_total = 8ULL << 30;
    fake.hold = afpGetVolParms;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));
    before = fake.volume.stat;

    if (ml_statfs_ask(&fake.volume, &a, record_finish, &f) != ML_ASK_ARMED
            || afp_fake_server_wait_held(&fake) != 0 || finish_runs(&f) != 0) {
        ret = 2;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !ran_at_the_reply(&f)) {
        ret = 3;
    } else if (ret == 0 && (ml_statfs_answer(&a, &st) != 0
                            || st.f_bsize != 4096
                            || st.f_blocks != (8ULL << 30) / 4096
                            || st.f_bfree != (3ULL << 30) / 4096)) {
        ret = 4;
    } else if (ret == 0
               && memcmp(&before, &fake.volume.stat, sizeof(before)) != 0) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*! @brief A statfs with no finish, run on a thread of its own */
struct statfs_run {
    struct afp_volume *volume;
    struct statvfs st;
    int ret;
};

/*!
 * @brief Run a statfs with no finish
 *
 * @param[in,out] arg  the struct statfs_run
 * @returns NULL
 */
static void *run_statfs(void *arg)
{
    struct statfs_run *r = arg;
    r->ret = ml_statfs(r->volume, "/", &r->st);
    return NULL;
}

/*!
 * @brief A statfs with no finish takes the reply's block size
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_statfs_without_a_finish_reads_the_reply(void)
{
    struct afp_fake_server fake;
    struct statfs_run r;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume_free = 3ULL << 30;
    fake.volume_total = 8ULL << 30;
    fake.volume_block = 512;
    /* The reply comes after the answer's start. */
    fake.hold = afpGetVolParms;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    memset(&r, 0, sizeof(r));
    r.volume = &fake.volume;

    if (pthread_create(&thread, NULL, run_statfs, &r) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && (r.ret != 0 || r.st.f_bsize != 512
                     || r.st.f_blocks != (8ULL << 30) / 512)) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A lookup's ask is answered at its reply, which goes into the cache
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_lookup_answered_at_its_reply(void)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    struct ml_target t;
    struct finished f;
    struct ml_ask a;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpGetFileDirParms;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));
    memset(&t, 0, sizeof(t));
    t.did = AFP_ROOT_DID;
    snprintf(t.name, sizeof(t.name), "x");

    if (ll_wire_name(&fake.volume, t.name, t.afp_name) != 0
            || ml_entry_cached(&fake.volume, &t, &e) != 1) {
        ret = 2;
    } else if (ml_entry_ask(&fake.volume, &t, &a, record_finish, &f)
               != ML_ASK_ARMED || afp_fake_server_wait_held(&fake) != 0
               || finish_runs(&f) != 0) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !ran_at_the_reply(&f)) {
        ret = 4;
    } else if (ret == 0 && (ml_entry_answer(&a, &e) != 0
                            || e.cnid != FILE_NODE)) {
        ret = 5;
    } else if (ret == 0 && (ml_entry_cached(&fake.volume, &t, &e) != 0
                            || e.cnid != FILE_NODE)) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A lookup in a folder that is gone answers -ESTALE, storing no absence
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_lookup_in_a_gone_folder(void)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    struct ml_target t;
    struct finished f;
    struct ml_ask a;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refusals[0].command = afpGetFileDirParms;
    fake.refusals[0].code = kFPDirNotFound;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));
    memset(&t, 0, sizeof(t));
    t.did = AFP_ROOT_DID;
    snprintf(t.name, sizeof(t.name), "x");

    if (ll_wire_name(&fake.volume, t.name, t.afp_name) != 0) {
        ret = 2;
    } else if (ml_entry_ask(&fake.volume, &t, &a, record_finish, &f)
               != ML_ASK_ARMED || await_finish(&f) != 1) {
        ret = 3;
    } else if (ml_entry_answer(&a, &e) != -ESTALE) {
        ret = 4;
    } else if (ml_entry_cached(&fake.volume, &t, &e) != 1) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A getattr at a live record with no parameters is answered at its reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_getattr_answered_at_its_reply(void)
{
    struct afp_fake_server fake;
    struct dir_cache_counts before;
    struct dir_cache_counts after;
    struct finished f;
    struct ml_ask a;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The record's read is answered; the ask's is held. */
    fake.hold = afpGetFileDirParms;
    fake.hold_skip = 1;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));

    if (store_record(&fake) != 0) {
        ret = 2;
    } else {
        dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "x", 0);
        dir_cache_counts(&fake.volume, &before);

        if (ml_getattr_cached(&fake.volume, FILE_NODE, 0, &st) != 1) {
            ret = 3;
        } else if (ml_getattr_ask(&fake.volume, FILE_NODE, 0, NULL, &a,
                                  record_finish, &f) != ML_ASK_ARMED
                   || afp_fake_server_wait_held(&fake) != 0
                   || finish_runs(&f) != 0) {
            ret = 4;
        }

        /* The address came from the cache: one hit. */
        dir_cache_counts(&fake.volume, &after);

        if (ret == 0 && after.hits != before.hits + 1) {
            ret = 8;
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !ran_at_the_reply(&f)) {
        ret = 5;
    } else if (ret == 0 && (ml_getattr_answer(&a, &st) != 0
                            || st.st_ino != FILE_NODE)) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret == 0 && afp_fake_server_received(&fake, afpGetFileDirParms) != 2
           ? 7 : ret;
}

/*!
 * @brief A getattr whose record's folder is gone answers -ESTALE
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_getattr_of_a_gone_folder(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct ml_ask a;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The record's read is answered; the ask's meets no folder. */
    fake.refusals[0].command = afpGetFileDirParms;
    fake.refusals[0].nth = 1;
    fake.refusals[0].code = kFPDirNotFound;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));

    if (store_record(&fake) != 0) {
        ret = 2;
    } else {
        dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "x", 0);

        if (ml_getattr_ask(&fake.volume, FILE_NODE, 0, NULL, &a,
                           record_finish, &f) != ML_ASK_ARMED
                || await_finish(&f) != 1) {
            ret = 3;
        } else if (ml_getattr_answer(&a, &st) != -ESTALE) {
            ret = 4;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Read an open file's attributes as the front end or the worker does
 *
 * @param[in,out] fake    the fake server, started
 * @param[in]     fp      the open file's fork
 * @param[in]     worker  1 for the worker's getattr
 * @param[out]    st      receives the attributes
 * @returns 0, or a negative errno
 */
static int open_getattr(struct afp_fake_server *fake, struct afp_file_info *fp,
                        int worker, struct stat *st)
{
    struct ml_ask a;
    int rc;

    if (worker) {
        return ml_getattr_node(&fake->volume, FILE_NODE, 0, fp, st);
    }

    if (ml_getattr_cached(&fake->volume, FILE_NODE, 0, st) == 0) {
        return 0;
    }

    memset(&a, 0, sizeof(a));
    rc = ml_getattr_ask(&fake->volume, FILE_NODE, 0, fp, &a, NULL, NULL);
    return rc < 0 ? rc : ml_getattr_answer(&a, st);
}

/*!
 * @brief An open file's getattrs, one a second for three minutes, ask the
 *        server once a parameters' life, past the name's identity too
 *
 * @param[in] worker  1 for the worker's getattr, 0 for the front end's
 * @returns 0, or the number of the step that failed
 */
static int utest_open_file_getattrs_ask_once_a_parameters_life(int worker)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    unsigned int asked;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* FPGetForkParms answers the fork's own file's node ID. */
    fake.forks_numbered = 1;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    if (store_record(&fake) != 0
            || ml_open(&fake.volume, "/x", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    for (unsigned int s = 0; ret == 0 && s < 180; s++) {
        case_now++;
        ret = open_getattr(&fake, fp, worker, &st) != 0 ? 3 : 0;
    }

    asked = afp_fake_server_count(&fake, afpGetForkParms);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    /* The table's dates give the parameters their shortest life. */
    return asked <= 180 / DIR_CACHE_STAT_TTL_MIN + 1 ? 0 : 4;
}

/*!
 * @brief A change of an open file while its FPGetForkParms is out keeps the
 *        reply's parameters out of the cache
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_file_change_keeps_a_sent_reply_out(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct finished f;
    struct ml_ask a;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.forks_numbered = 1;
    fake.hold = afpGetForkParms;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));

    if (ml_open(&fake.volume, "/x", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    case_now += DIR_CACHE_STAT_TTL_MAX + 1;

    if (ml_getattr_ask(&fake.volume, FILE_NODE, 0, fp, &a, record_finish, &f)
            != ML_ASK_ARMED || afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    /* A write's forget of the file, as ll_fork_changed() makes it */
    dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "x", FILE_NODE);
    afp_fake_server_release(&fake);

    if (ret == 0 && (await_finish(&f) != 1 || ml_getattr_answer(&a, &st) != 0
                     || st.st_ino != FILE_NODE)) {
        ret = 4;
    } else if (ret == 0
               && ml_getattr_cached(&fake.volume, FILE_NODE, 0, &st) != 1) {
        ret = 5;
    }

    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Two getattrs of an open file whose FPGetForkParms replies are stored
 *        out of their order keep the later request's parameters
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_file_replies_stored_out_of_order(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct ml_ask first;
    struct ml_ask second;
    struct stat later;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.forks_numbered = 1;
    fake.params_date = htonl(1000);

    if (asks_start(&fake) != 0) {
        return 1;
    }

    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));

    if (store_record(&fake) != 0
            || ml_open(&fake.volume, "/x", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    case_now += DIR_CACHE_STAT_TTL_MAX + 1;

    /* The first reply is in, not yet stored, when the second is sent. */
    if (ml_getattr_ask(&fake.volume, FILE_NODE, 0, fp, &first, NULL, NULL) < 0
            || afp_call_wait(&first.call) != kFPNoErr) {
        ret = 3;
    } else {
        pthread_mutex_lock(&fake.lock);
        fake.params_date = htonl(2000);
        pthread_mutex_unlock(&fake.lock);

        if (ml_getattr_ask(&fake.volume, FILE_NODE, 0, fp, &second, NULL,
                           NULL) < 0
                || ml_getattr_answer(&second, &later) != 0
                || ml_getattr_answer(&first, &st) != 0) {
            ret = 4;
        } else if (ml_getattr_cached(&fake.volume, FILE_NODE, 0, &st) != 0
                   || st.st_mtime != later.st_mtime) {
            ret = 5;
        }
    }

    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A getattr of no object answers -ESTALE and stores the name's absence
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_getattr_of_no_object_stores_its_absence(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct ml_target t = { AFP_ROOT_DID, "x", "x" };
    struct afp_dirent e;
    struct ml_ask a;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The record's read is answered; the ask's meets no object. */
    fake.refusals[0].command = afpGetFileDirParms;
    fake.refusals[0].nth = 1;
    fake.refusals[0].code = kFPObjectNotFound;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));

    if (store_record(&fake) != 0) {
        ret = 2;
    } else {
        dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "x", 0);

        if (ml_getattr_ask(&fake.volume, FILE_NODE, 0, NULL, &a,
                           record_finish, &f) != ML_ASK_ARMED
                || await_finish(&f) != 1) {
            ret = 3;
        } else if (ml_getattr_answer(&a, &st) != -ESTALE) {
            ret = 4;
        } else if (ml_entry_cached(&fake.volume, &t, &e) != -ENOENT) {
            ret = 5;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A getattr at a lapsed record is answered on the worker, with no finish
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_getattr_of_a_lapsed_record_on_the_worker(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct ml_ask a;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));

    if (store_record(&fake) != 0) {
        ret = 2;
    } else {
        case_now += DIR_CACHE_DID_TTL + 1;

        if (ml_getattr_cached(&fake.volume, FILE_NODE, 0, &st) != 1) {
            ret = 3;
        } else if (ml_getattr_ask(&fake.volume, FILE_NODE, 0, NULL, &a,
                                  record_finish, &f) != ML_ASK_ANSWERED
                   || finish_runs(&f) != 0) {
            ret = 4;
        } else if (ml_getattr_answer(&a, &st) != 0 || st.st_ino != FILE_NODE) {
            ret = 5;
        }
    }

    afp_fake_server_stop(&fake);
    return ret == 0 && afp_fake_server_received(&fake, afpGetFileDirParms) != 2
           ? 6 : ret;
}

/*!
 * @brief An open file's getattr whose FPGetForkParms a close refused answers
 *        from the record's parameters, else -ESTALE
 *
 * @param[in] with_parameters  1 for a record that holds parameters
 * @returns 0, or the number of the step that failed
 */
static int getattr_of_a_refused_fork(int with_parameters)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct finished f;
    struct ml_ask a;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refusals[0].command = afpGetForkParms;
    fake.refusals[0].code = kFPParamErr;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));

    if (store_record(&fake) != 0
            || ml_open_node(&fake.volume, FILE_NODE, 0, O_RDONLY, &fp) != 0) {
        ret = 2;
    } else {
        if (!with_parameters) {
            dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "x", 0);
        }

        if (ml_getattr_ask(&fake.volume, FILE_NODE, 0, NULL, &a,
                           record_finish, &f) != ML_ASK_ARMED) {
            ret = 3;
        } else if (await_finish(&f) != 1) {
            ret = 4;
        } else if (with_parameters ? ml_getattr_answer(&a, &st) != 0
                   || st.st_ino != FILE_NODE
                   : ml_getattr_answer(&a, &st) != -ESTALE) {
            ret = 5;
        }

        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return ret == 0 && afp_fake_server_received(&fake, afpGetForkParms) != 1
           ? 6 : ret;
}

/*!
 * @brief An attribute's length query is answered at its reply, and its value
 *        then from the cache: one FPGetExtAttr
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_xattr_length_answered_at_its_reply(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct ml_ask a;
    char value[8];
    int answer = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.xattr_value = "value";
    fake.hold = afpGetExtAttr;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));
    a.info = malloc(sizeof(*a.info));

    if (!a.info || store_record(&fake) != 0) {
        ret = 2;
    } else if (ml_getxattr_cached(&fake.volume, FILE_NODE, "user.k", &answer)
               != 1) {
        ret = 3;
    } else if (ml_getxattr_ask(&fake.volume, FILE_NODE, "user.k", &a,
                               record_finish, &f) != ML_ASK_ARMED
               || afp_fake_server_wait_held(&fake) != 0
               || finish_runs(&f) != 0) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !ran_at_the_reply(&f)) {
        ret = 5;
    } else if (ret == 0 && ml_getxattr_answer(&a) != 5) {
        ret = 6;
    } else if (ret == 0
               && (ml_getxattr_cached(&fake.volume, FILE_NODE, "user.k",
                                      &answer) != 0 || answer != 5)) {
        ret = 7;
    } else if (ret == 0
               && (ml_getxattr_node(&fake.volume, FILE_NODE, "user.k", value,
                                    sizeof(value)) != 5
                   || memcmp(value, "value", 5) != 0)) {
        ret = 8;
    }

    free(a.info);
    afp_fake_server_stop(&fake);
    return ret == 0 && afp_fake_server_received(&fake, afpGetExtAttr) != 1
           ? 9 : ret;
}

/*!
 * @brief An attribute's length query that meets no object answers -ESTALE,
 *        sends no fallback, and drops the object's record
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_xattr_length_of_no_object(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct ml_ask a;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.xattr_value = "value";
    fake.refusals[0].command = afpGetExtAttr;
    fake.refusals[0].code = kFPObjectNotFound;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));
    a.info = malloc(sizeof(*a.info));

    if (!a.info || store_record(&fake) != 0) {
        ret = 2;
    } else if (ml_getxattr_ask(&fake.volume, FILE_NODE, "user.k", &a,
                               record_finish, &f) != ML_ASK_ARMED
               || await_finish(&f) != 1) {
        ret = 3;
    } else if (ml_getxattr_answer(&a) != -ESTALE) {
        ret = 4;
    } else if (ml_getattr_cached(&fake.volume, FILE_NODE, 0, &st) != 1) {
        ret = 5;
    }

    free(a.info);
    afp_fake_server_stop(&fake);
    return ret == 0 && afp_fake_server_received(&fake, afpGetFileDirParms) != 1
           ? 6 : ret;
}

/*!
 * @brief An attribute list is answered at its reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_list_answered_at_its_reply(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct ml_ask a;
    char list[32];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.xattr_value = "value";
    fake.hold = afpListExtAttrs;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));
    a.info = malloc(sizeof(*a.info));

    if (!a.info || store_record(&fake) != 0) {
        ret = 2;
    } else if (ml_listxattr_ask(&fake.volume, FILE_NODE, list, sizeof(list),
                                &a, record_finish, &f) != ML_ASK_ARMED
               || afp_fake_server_wait_held(&fake) != 0
               || finish_runs(&f) != 0) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !ran_at_the_reply(&f)) {
        ret = 4;
    } else if (ret == 0 && (ml_listxattr_answer(&a, list, sizeof(list))
                            != (int) sizeof(LISTED)
                            || memcmp(list, LISTED, sizeof(LISTED)) != 0)) {
        ret = 5;
    }

    free(a.info);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief An attribute list that meets no object answers -ESTALE
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_list_of_no_object(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct ml_ask a;
    char list[32];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.xattr_value = "value";
    fake.refusals[0].command = afpListExtAttrs;
    fake.refusals[0].code = kFPObjectNotFound;

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));
    a.info = malloc(sizeof(*a.info));

    if (!a.info || store_record(&fake) != 0) {
        ret = 2;
    } else if (ml_listxattr_ask(&fake.volume, FILE_NODE, list, sizeof(list),
                                &a, record_finish, &f) != ML_ASK_ARMED
               || await_finish(&f) != 1) {
        ret = 3;
    } else if (ml_listxattr_answer(&a, list, sizeof(list)) != -ESTALE) {
        ret = 4;
    }

    free(a.info);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief An attribute list of a number whose record lapsed is answered on
 *        the worker, into the list the ask was given
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_list_of_a_lapsed_record_on_the_worker(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct ml_ask a;
    char list[32];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.xattr_value = "value";
    /* The fallback by the number finds the file at its parent and name. */
    fake.params_parent = AFP_ROOT_DID;
    fake.params_name = "x";

    if (asks_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f);
    memset(&a, 0, sizeof(a));
    memset(list, 0, sizeof(list));
    a.info = malloc(sizeof(*a.info));

    if (!a.info || store_record(&fake) != 0) {
        ret = 2;
    } else {
        case_now += DIR_CACHE_DID_TTL + 1;

        if (ml_listxattr_ask(&fake.volume, FILE_NODE, list, sizeof(list), &a,
                             record_finish, &f) != ML_ASK_ANSWERED
                || finish_runs(&f) != 0) {
            ret = 3;
        } else if (ml_listxattr_answer(&a, list, sizeof(list))
                   != (int) sizeof(LISTED)
                   || memcmp(list, LISTED, sizeof(LISTED)) != 0) {
            ret = 4;
        }
    }

    free(a.info);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Run the asks' cases
 *
 * @param[in] argc  argument count
 * @param[in] argv  --tap for TAP output
 * @returns EXIT_SUCCESS, or EXIT_FAILURE when a case failed
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    TEST_int(init_uams(), 0, "the login methods are registered");
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_statfs_answered_at_its_reply(), 0,
             "a statfs is answered at its reply, its figures in its record "
             "and the volume's left as they were");
    TEST_int(utest_statfs_without_a_finish_reads_the_reply(), 0,
             "a statfs with no finish takes the reply's block size");
    TEST_int(utest_lookup_answered_at_its_reply(), 0,
             "a lookup is answered at its reply, which goes into the cache");
    TEST_int(utest_lookup_in_a_gone_folder(), 0,
             "a lookup in a folder that is gone answers ESTALE and stores no "
             "absence");
    TEST_int(utest_getattr_answered_at_its_reply(), 0,
             "a getattr at a live record without parameters is answered at "
             "its reply");
    TEST_int(utest_getattr_of_a_gone_folder(), 0,
             "a getattr whose record's folder is gone answers ESTALE");
    TEST_int(utest_getattr_of_no_object_stores_its_absence(), 0,
             "a getattr's reply of no object answers ESTALE and stores the "
             "name's absence");
    TEST_int(utest_open_file_getattrs_ask_once_a_parameters_life(0), 0,
             "getattrs of an open file ask the server once a parameters' "
             "life, by the ask");
    TEST_int(utest_open_file_getattrs_ask_once_a_parameters_life(1), 0,
             "and so on the worker");
    TEST_int(utest_open_file_change_keeps_a_sent_reply_out(), 0,
             "a change of an open file while its FPGetForkParms is out keeps "
             "the reply out of the cache");
    TEST_int(utest_open_file_replies_stored_out_of_order(), 0,
             "two FPGetForkParms replies of an open file stored out of their "
             "order keep the later request's parameters");
    TEST_int(utest_getattr_of_a_lapsed_record_on_the_worker(), 0,
             "a getattr at a lapsed record is answered on the worker, with "
             "no finish");
    TEST_int(getattr_of_a_refused_fork(1), 0,
             "a getattr whose FPGetForkParms is refused answers from the "
             "live record");
    TEST_int(getattr_of_a_refused_fork(0), 0,
             "and answers ESTALE where the record holds no parameters");
    TEST_int(utest_xattr_length_answered_at_its_reply(), 0,
             "an attribute's length is answered at its reply and its value "
             "from the cache, one FPGetExtAttr");
    TEST_int(utest_xattr_length_of_no_object(), 0,
             "an attribute's length of no object answers ESTALE with no "
             "fallback");
    TEST_int(utest_list_answered_at_its_reply(), 0,
             "an attribute list is answered at its reply");
    TEST_int(utest_list_of_no_object(), 0,
             "an attribute list of no object answers ESTALE");
    TEST_int(utest_list_of_a_lapsed_record_on_the_worker(), 0,
             "an attribute list at a lapsed record is answered on the "
             "worker, into the ask's list");
    return test_tap_finish();
}
