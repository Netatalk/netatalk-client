/*
    test_metadata_requests.c: the requests of creates and metadata changes

    Copyright (C) 2026 Andy Lemin (andylemin)

    This program can be distributed under the terms of the GNU GPL.
    See the file COPYING.
*/

/*!
 * @file
 * @brief Unit tests of the requests that creates and metadata changes send
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <utime.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/did.h"
#include "lib/dsi.h"
#include "lib/forklist.h"
#include "lib/lowlevel.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "lib/resource.h"
#include "lib/uam_registry.h"
#include "path_forms.h"
#include "ring_helpers.h"
#include "tap.h"

static unsigned int failed_probes;

/*!
 * @brief Drop a log line of the library, counting a reconnect's failed probe
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  the line's level
 * @param[in] message   the line
 */
static void discard_log(void *priv, enum logtypes logtype, int loglevel,
                        const char *message)
{
    (void) priv;
    (void) logtype;

    if (loglevel == LOG_WARNING
            && strstr(message, " while reconnecting to ") != NULL) {
        __atomic_add_fetch(&failed_probes, 1, __ATOMIC_RELAXED);
    }
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = discard_log,
};

/*!
 * @brief An exclusive open of a name taken fails at its soft create
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_exclusive_open_of_a_name_taken_fails(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.name_taken = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/file", O_RDWR | O_CREAT | O_EXCL, &fp);
    afp_fake_server_stop(&fake);

    if (rc != -EEXIST) {
        return 2;
    }

    return fake.ncommands == 1 ? 0 : 3;
}

/*!
 * @brief An O_TRUNC open that finds the file it would create empties it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_that_finds_the_file_empties_it(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.name_taken = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/file", O_RDWR | O_CREAT | O_TRUNC, &fp);

    if (rc == 0) {
        rc = ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return fake.ncommands == 4 && fake.commands[2] == afpSetForkParms
           ? 0 : 3;
}

/*!
 * @brief An open without write access creates the file it names
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_without_write_access_creates(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/file", O_RDONLY | O_CREAT, &fp);

    if (rc == 0) {
        rc = ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return fake.commands[0] == afpCreateFile ? 0 : 3;
}

/*!
 * @brief A create the server refuses as read-only fails with EROFS
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_only_create_fails_with_erofs(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.read_only = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_creat(&fake.volume, "/file", 0644, NULL);
    afp_fake_server_stop(&fake);
    return rc == -EROFS ? 0 : 2;
}

/*!
 * @brief An open the server refuses removes the file its create made
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_open_removes_its_file(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpOpenFork;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/file", O_RDWR | O_CREAT, &fp);
    afp_fake_server_stop(&fake);

    if (rc != -EACCES) {
        return 2;
    }

    return fake.ncommands == 3 && fake.commands[2] == afpDelete ? 0 : 3;
}

/*!
 * @brief A truncation by path the server refuses closes its fork
 *
 * The fork's record leaves the volume's list too.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_truncation_closes_its_fork(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpSetForkParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_truncate(&fake.volume, "/file", 100);
    afp_fake_server_stop(&fake);

    if (rc != -EACCES) {
        return 2;
    }

    if (fake.ncommands != 3 || fake.commands[2] != afpCloseFork) {
        return 3;
    }

    return fake.volume.open_forks == NULL ? 0 : 4;
}

/*!
 * @brief A lookup the server refuses stops each operation
 *
 * Each caller gets an errno, not the server's code, and sends nothing after the
 * lookup, a delete's type lookup too; a failed open hands back no record.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_lookup_stops_each_operation(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    char target[16];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpGetFileDirParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_creat(&fake.volume, "/dir/file", 0644, NULL) != -EACCES) {
        ret = 2;
    } else if (ml_unlink(&fake.volume, "/dir/file") != -EACCES) {
        ret = 3;
    } else if (ml_mkdir(&fake.volume, "/dir/sub", 0755) != -EACCES) {
        ret = 4;
    } else if (ml_rmdir(&fake.volume, "/dir/sub") != -EACCES) {
        ret = 5;
    } else if (readlink_path(&fake.volume, "/dir/link", target,
                             sizeof(target)) != -EACCES) {
        ret = 6;
    } else if (symlink_path(&fake.volume, "target", "/dir/link") != -EACCES) {
        ret = 7;
    } else if (ml_unlink(&fake.volume, "/file") != -EACCES) {
        ret = 8;
    } else if (ml_open(&fake.volume, "/dir/file", O_RDONLY, &fp) != -EACCES
               || fp != NULL) {
        ret = 9;
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    return fake.ncommands == 8 ? 0 : 10;
}

/*! The cache's clock in the cases that age its records */
static time_t walk_now;

/*!
 * @brief Give the time the cases set
 *
 * @returns walk_now
 */
static time_t walk_clock(void)
{
    return walk_now;
}

/*!
 * @brief Give the milliseconds between two readings of a clock
 *
 * @param[in] from  the earlier reading
 * @param[in] to    the later one
 * @returns the milliseconds from the one to the other
 */
static long elapsed_ms(const struct timespec *from, const struct timespec *to)
{
    return (long)(to->tv_sec - from->tv_sec) * 1000L
           + (to->tv_nsec - from->tv_nsec) / 1000000L;
}

/*!
 * @brief Give a fake server folders whose node IDs follow their directory
 *
 * A folder in the root answers node 30, one below it its directory's plus one.
 *
 * @param[in,out] fake  the fake server, zeroed but for the case's own knobs
 */
static void folders_of(struct afp_fake_server *fake)
{
    fake->file_params = 1;
    fake->params_dir = fake->params_dirs == 0;
    fake->params_cnid = 30;
    fake->params_chain = 1;
}

/*!
 * @brief Start a fake server whose folders' node IDs follow their directory
 *
 * @param[in,out] fake  the fake server, zeroed but for the case's own knobs
 * @returns 0, or -1 when the server cannot start
 */
static int folders_start(struct afp_fake_server *fake)
{
    folders_of(fake);

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    walk_now = 1000;
    fake->volume.cache.clock = walk_clock;
    fake->volume.cache.wall = walk_clock;
    return 0;
}

/*!
 * @brief Open a fake server's session, whose replay cache sizes the ring
 *
 * The caller set the cache's size, with replay_cache, before the start.
 *
 * @param[in,out] fake  the started fake server
 * @returns 0, or -1 when the open fails or the ring takes another length
 */
static int open_with_replay_cache(struct afp_fake_server *fake)
{
    if (afpc_dsi_opensession(fake->server) != 0) {
        return -1;
    }

    return ring_length(fake->server) == fake->replay_cache_size ? 0 : -1;
}

/*!
 * @brief Whether a recorded request is the lookup of a name in a directory
 *
 * @param[in] fake   the fake server
 * @param[in] index  the request, among those recorded
 * @param[in] did    the directory
 * @param[in] name   the name, of 40 bytes at most
 * @returns 1 when it is, 0 otherwise
 */
static int lookup_of(const struct afp_fake_server *fake, unsigned int index,
                     uint32_t did, const char *name)
{
    const unsigned char *request = fake->requests[index];
    const size_t len = strlen(name);
    uint32_t request_did;
    uint16_t request_len;
    memcpy(&request_did, request + 4, sizeof(request_did));
    memcpy(&request_len, request + 17, sizeof(request_len));
    return index < fake->ncommands
           && fake->commands[index] == afpGetFileDirParms
           && ntohl(request_did) == did && request[12] == kFPUTF8Name
           && ntohs(request_len) == len
           && memcmp(request + 19, name, len) == 0;
}

/*!
 * @brief Whether a recorded lookup asks for a folder's offspring count
 *
 * @param[in] fake   the fake server
 * @param[in] index  the request, among those recorded
 * @returns 1 when its directory bitmap holds the count, 0 otherwise
 */
static int lookup_reads_the_count(const struct afp_fake_server *fake,
                                  unsigned int index)
{
    uint16_t dirbitmap;
    memcpy(&dirbitmap, fake->requests[index] + 10, sizeof(dirbitmap));
    return (ntohs(dirbitmap) & kFPOffspringCountBit) != 0;
}

/*! A walk on a thread of its own, and its result. */
struct walk_call {
    struct afp_volume *volume;
    const char *path;
    unsigned int did;
    int result;    /*!< the call's, 1 until it returns */
    uint64_t out;  /*!< the server's requests still out when it returned */
};

/*!
 * @brief Resolve a path, as a walk's thread does
 *
 * @param[in,out] arg  the walk, which receives the call's result, did and out
 * @returns NULL
 */
static void *walk_path(void *arg)
{
    struct walk_call *w = arg;
    char name[AFPC_MAX_NAME_BYTES];
    __atomic_store_n(&w->result,
                     dir_cache_resolve(w->volume, w->path, &w->did, name),
                     __ATOMIC_RELEASE);
    w->out = ring_out(w->volume->server);
    return NULL;
}

/*!
 * @brief Resolve a path afresh from the server, as a listing's retry does
 *
 * @param[in,out] arg  the walk, whose result and did receive the call's
 * @returns NULL
 */
static void *walk_path_fresh(void *arg)
{
    struct walk_call *w = arg;
    char name[AFPC_MAX_NAME_BYTES];
    w->result = dir_cache_resolve_fresh(w->volume, w->path, &w->did, name);
    return NULL;
}

/*!
 * @brief Start a walk on a thread of its own
 *
 * @param[out] w       the walk
 * @param[out] thread  receives its thread
 * @param[in]  volume  the volume
 * @param[in]  path    the path it resolves
 * @returns 0, or -1 when the thread does not start
 */
static int walk_apart(struct walk_call *w, pthread_t *thread,
                      struct afp_volume *volume, const char *path)
{
    w->volume = volume;
    w->path = path;
    w->did = 0;
    w->result = 1;
    return pthread_create(thread, NULL, walk_path, w) == 0 ? 0 : -1;
}

/*!
 * @brief Directories whose records have lapsed are looked up together
 *
 * The server holds the second walk's first lookup.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_lapsed_directories_are_looked_up_together(void)
{
    struct afp_fake_server fake;
    struct walk_call walk;
    struct afp_dirent e;
    pthread_t thread;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpGetFileDirParms;
    fake.hold_skip = 3;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
            || did != 32 || strcmp(name, "file") != 0) {
        ret = 2;
    } else if (afp_fake_server_count(&fake, afpGetFileDirParms) != 3
               || !lookup_of(&fake, 0, AFP_ROOT_DID, "a")
               || !lookup_of(&fake, 1, 30, "b")
               || !lookup_of(&fake, 2, 31, "c")
               || !lookup_reads_the_count(&fake, 0)
               || !lookup_reads_the_count(&fake, 1)
               || !lookup_reads_the_count(&fake, 2)) {
        ret = 3;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (walk_apart(&walk, &thread, &fake.volume, "/a/b/c/file") != 0) {
        afp_fake_server_stop(&fake);
        return 4;
    }

    if (afp_fake_server_wait_held(&fake) != 0 && ret == 0) {
        ret = 5;
    }

    ring_await_out(fake.server, 3);

    if (ret == 0 && ring_lead_wait(fake.server) != DSI_REPLY_WAIT) {
        ret = 6;
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && (walk.result != 0 || walk.did != 32)) {
        ret = 7;
    } else if (ret == 0
               && (afp_fake_server_count(&fake, afpGetFileDirParms) != 6
                   || !lookup_of(&fake, 3, AFP_ROOT_DID, "a")
                   || !lookup_of(&fake, 4, 30, "b")
                   || !lookup_of(&fake, 5, 31, "c"))) {
        ret = 8;
    } else if (ret == 0
               && (!(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "a", &e)
                     & DIR_CACHE_DID) || e.cnid != 30
                   || !(dir_cache_lookup(&fake.volume, 30, "b", &e)
                        & DIR_CACHE_DID) || e.cnid != 31
                   || !(dir_cache_lookup(&fake.volume, 31, "c", &e)
                        & DIR_CACHE_DID) || e.cnid != 32)) {
        ret = 9;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A path ending in a slash names its last folder, the records lapsed
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_trailing_slash_names_the_last_folder(void)
{
    struct afp_fake_server fake;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
            || did != 32) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (ret == 0
            && (dir_cache_resolve(&fake.volume, "/a/b/c/", &did, name) != 0
                || did != 31 || strcmp(name, "c") != 0)) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A walk that reads every component looks its folders up together
 *
 * The records stay fresh; the server holds the second walk's first lookup.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_fresh_walk_looks_folders_up_together(void)
{
    struct afp_fake_server fake;
    struct walk_call walk;
    pthread_t thread;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpGetFileDirParms;
    fake.hold_skip = 3;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
            || did != 32
            || afp_fake_server_count(&fake, afpGetFileDirParms) != 3) {
        ret = 2;
    }

    walk.volume = &fake.volume;
    walk.path = "/a/b/c/file";
    walk.did = 0;
    walk.result = 1;

    if (pthread_create(&thread, NULL, walk_path_fresh, &walk) != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (afp_fake_server_wait_held(&fake) != 0 && ret == 0) {
        ret = 4;
    }

    ring_await_out(fake.server, 3);
    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && (walk.result != 0 || walk.did != 32)) {
        ret = 5;
    } else if (ret == 0
               && (afp_fake_server_count(&fake, afpGetFileDirParms) != 6
                   || !lookup_of(&fake, 3, AFP_ROOT_DID, "a")
                   || !lookup_of(&fake, 4, 30, "b")
                   || !lookup_of(&fake, 5, 31, "c"))) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A directory the cache still answers for is not asked for again
 *
 * At the last walk only a's record, the oldest by 50 s, has lapsed.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_cached_directory_is_not_asked_again(void)
{
    struct afp_fake_server fake;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/file", &did, name) != 0) {
        ret = 2;
    }

    walk_now += 50;

    if (ret == 0
            && (dir_cache_resolve(&fake.volume, "/a/b/c/d/file", &did, name)
                != 0 || did != 33
                || afp_fake_server_count(&fake, afpGetFileDirParms) != 4)) {
        ret = 3;
    }

    walk_now += DIR_CACHE_DID_TTL - 49;

    if (ret == 0
            && (dir_cache_resolve(&fake.volume, "/a/b/c/d/file", &did, name)
                != 0 || did != 33)) {
        ret = 4;
    } else if (ret == 0
               && (afp_fake_server_count(&fake, afpGetFileDirParms) != 5
                   || !lookup_of(&fake, 4, AFP_ROOT_DID, "a"))) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief An answer that names another ID ends the lookups sent with it
 *
 * The second walk's first answer moves a from node 30 to 130.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_moved_directory_ends_the_lookups_together(void)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_moved = 4;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
            || did != 32) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (ret == 0
            && (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
                || did != 132)) {
        ret = 3;
    } else if (ret == 0
               && (afp_fake_server_count(&fake, afpGetFileDirParms) != 8
                   || !lookup_of(&fake, 6, 130, "b")
                   || !lookup_of(&fake, 7, 131, "c"))) {
        ret = 4;
    } else if (ret == 0
               && (dir_cache_lookup(&fake.volume, 30, "b", &e) != 0
                   || dir_cache_lookup(&fake.volume, 31, "c", &e) != 0)) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A later lookup's "not found" is stored as an absence
 *
 * The name missing is the second walk's third, or with behind its second.
 *
 * @param[in] behind  whether the name is missing behind a folder dated later
 * @returns 0, or the number of the step that failed
 */
static int utest_later_not_found_is_stored(int behind)
{
    const unsigned int parent = behind ? 30 : 31;
    const char *missing = behind ? "b" : "c";
    struct afp_fake_server fake;
    struct afp_dirent e;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpGetFileDirParms;
    fake.refuse_skip = behind ? 4 : 5;
    fake.refusal = kFPObjectNotFound;
    fake.params_later = behind ? 4 : 0;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (ret == 0
            && dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name)
            != -ENOENT) {
        ret = 3;
    } else if (ret == 0
               && afp_fake_server_count(&fake, afpGetFileDirParms) != 6) {
        ret = 4;
    } else if (ret == 0
               && !(dir_cache_lookup(&fake.volume, parent, missing, &e)
                    & DIR_CACHE_NEGATIVE)) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Lookups the server leaves unanswered fail at the connection's expiry
 *
 * The session is a listener's, for the loop's expiry.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unanswered_lookups_fail_at_the_expiry(void)
{
    static const char path[] = "/a/b/c/d/e/f/g/h/file";
    struct afp_connection_request request;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct walk_call walk;
    struct dsi_call own;
    struct timespec start;
    struct timespec end;
    pthread_t thread;
    uint64_t turn;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;
    folders_of(&fake);

    if (init_uams() != 0 || afp_fake_server_listen(&fake) != 0) {
        return 1;
    }

    memset(&request, 0, sizeof(request));
    afp_default_url(&request.url);
    snprintf(request.url.servername, sizeof(request.url.servername),
             "127.0.0.1");
    request.url.port = ntohs(fake.listen_addr.sin_port);
    request.uam_mask = UAM_NOUSERAUTHENT;
    server = afp_server_full_connect(NULL, &request);
    volume = server ? find_volume_by_name(server, "vol") : NULL;

    if (volume == NULL
            || afp_connect_volume(volume, server, mesg, &len, sizeof(mesg))
            != 0) {
        if (server) {
            afp_server_remove(server);
        }

        afp_fake_server_stop_listening(&fake);
        return 2;
    }

    walk_now = 1000;
    volume->cache.clock = walk_clock;
    volume->cache.wall = walk_clock;

    if (dir_cache_resolve(volume, path, &did, name) != 0 || did != 37) {
        ret = 3;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;
    fake.hold = afpZzzzz;
    turn = ring_tail(server);

    if (ret == 0
            && (ring_ask(server, &own, afpZzzzz, DSI_REPLY_WAIT, NULL,
                         NULL) != 0
                || afp_fake_server_wait_held(&fake) != 0)) {
        ret = 4;
    } else if (ret == 0 && walk_apart(&walk, &thread, volume, path) != 0) {
        ret = 5;
    } else if (ret == 0) {
        /* The head falls due a second after its send, once the walk's eight
         * are behind it. */
        ring_await_out(server, 9);
        clock_gettime(CLOCK_MONOTONIC, &start);
        ring_backdate(server, DSI_REPLY_WAIT - 1);
        signal_main_thread();
        pthread_join(thread, NULL);
        clock_gettime(CLOCK_MONOTONIC, &end);

        if (walk.result != -EIO || afpc_dsi_call_wait(server, &own)
                != ETIMEDOUT) {
            ret = 6;
        } else if (elapsed_ms(&start, &end) >= 20000) {
            ret = 7;
        } else if (!ring_ended_current(server)) {
            ret = 8;
        } else if (ring_tail(server) - turn != 9) {
            /* The test's request and the walk's eight went out together. */
            ret = 9;
        }
    }

    afp_fake_server_release(&fake);
    afp_server_remove(server);
    afp_fake_server_stop_listening(&fake);
    return ret;
}

/*!
 * @brief A walk on a dropped connection tries one reconnect
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_dropped_walk_tries_one_reconnect(void)
{
    static const char path[] = "/a/b/c/d/file";
    struct afp_connection_request request;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int did = 0;
    unsigned int probes;
    char name[AFPC_MAX_NAME_BYTES];
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;
    folders_of(&fake);

    if (init_uams() != 0 || afp_fake_server_listen(&fake) != 0) {
        return 1;
    }

    memset(&request, 0, sizeof(request));
    afp_default_url(&request.url);
    snprintf(request.url.servername, sizeof(request.url.servername),
             "127.0.0.1");
    request.url.port = ntohs(fake.listen_addr.sin_port);
    request.uam_mask = UAM_NOUSERAUTHENT;
    server = afp_server_full_connect(NULL, &request);
    volume = server ? find_volume_by_name(server, "vol") : NULL;

    if (volume == NULL
            || afp_connect_volume(volume, server, mesg, &len, sizeof(mesg))
            != 0) {
        if (server) {
            afp_server_remove(server);
        }

        afp_fake_server_stop_listening(&fake);
        return 2;
    }

    walk_now = 1000;
    volume->cache.clock = walk_clock;
    volume->cache.wall = walk_clock;

    if (dir_cache_resolve(volume, path, &did, name) != 0 || did != 33) {
        afp_server_remove(server);
        afp_fake_server_stop_listening(&fake);
        return 3;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;
    afp_fake_server_stop_listening(&fake);
    loop_disconnect(server);
    probes = __atomic_load_n(&failed_probes, __ATOMIC_RELAXED);
    rc = dir_cache_resolve(volume, path, &did, name);
    probes = __atomic_load_n(&failed_probes, __ATOMIC_RELAXED) - probes;
    afp_server_remove(server);

    if (rc != -EIO) {
        return 4;
    }

    if (probes != 1) {
        printf("# the walk's reconnects probed the server %u times\n", probes);
        return 5;
    }

    return 0;
}

/*!
 * @brief A name the volume refuses is asked for after the directory before it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_name_ends_the_lookups_before_it(void)
{
    struct afp_fake_server fake;
    char path[320];
    char long_name[301];
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(long_name, 'n', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';

    if (folders_start(&fake) != 0) {
        return 1;
    }

    snprintf(path, sizeof(path), "/%s/x/file", long_name);

    if (dir_cache_resolve(&fake.volume, path, &did, name) != -ENAMETOOLONG
            || afp_fake_server_count(&fake, afpGetFileDirParms) != 0) {
        ret = 2;
    } else if (dir_cache_resolve(&fake.volume, "/a/file", &did, name) != 0) {
        ret = 3;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;
    snprintf(path, sizeof(path), "/a/%s/x/file", long_name);

    if (ret == 0
            && (dir_cache_resolve(&fake.volume, path, &did, name)
                != -ENAMETOOLONG
                || afp_fake_server_count(&fake, afpGetFileDirParms) != 2
                || !lookup_of(&fake, 1, AFP_ROOT_DID, "a"))) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief No more than eight lookups go together
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_eight_lookups_go_together(void)
{
    static const char path[] = "/a/b/c/d/e/f/g/h/i/j/file";
    struct afp_fake_server fake;
    struct walk_call walk;
    pthread_t thread;
    uint64_t waits;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpGetFileDirParms;
    fake.hold_skip = 10;
    fake.replay_cache = 1;
    fake.replay_cache_size = 8;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (open_with_replay_cache(&fake) != 0
            || dir_cache_resolve(&fake.volume, path, &did, name) != 0
            || did != 39) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;
    waits = ring_place_waits(fake.server);

    if (walk_apart(&walk, &thread, &fake.volume, path) != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (afp_fake_server_wait_held(&fake) != 0 && ret == 0) {
        ret = 4;
    }

    ring_await_out(fake.server, 8);
    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0
            && (walk.result != 0 || walk.did != 39
                || afp_fake_server_count(&fake, afpGetFileDirParms) != 20
                || !lookup_of(&fake, 17, 36, "h")
                || !lookup_of(&fake, 18, 37, "i"))) {
        ret = 5;
    } else if (ret == 0 && ring_place_waits(fake.server) != waits) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A file on the path ends the lookups sent with it
 *
 * The fifth answer is the second walk's lookup of b.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_file_on_the_path_ends_the_lookups(void)
{
    struct afp_fake_server fake;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* Every answer but the fifth is a folder's. */
    fake.params_dirs = 0x2f;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (ret == 0
            && dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name)
            != -ENOTDIR) {
        ret = 3;
    } else if (ret == 0
               && afp_fake_server_count(&fake, afpGetFileDirParms) != 6) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A lookup's answer that a removal overtook is not stored
 *
 * The removal falls in node 30, a, the directory b is in.
 *
 * @param[in] later  whether the second walk finds the folders dated later
 * @returns 0, or the number of the step that failed
 */
static int utest_overtaken_lookup_is_not_stored(int later)
{
    struct afp_fake_server fake;
    struct walk_call walk;
    struct afp_dirent e;
    pthread_t thread;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpGetFileDirParms;
    fake.hold_skip = 3;
    fake.params_later = later ? 4 : 0;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (walk_apart(&walk, &thread, &fake.volume, "/a/b/c/file") != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    }

    dir_cache_remove(&fake.volume, 30, "elsewhere");
    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && (walk.result != 0 || walk.did != 32)) {
        ret = 5;
    } else if (ret == 0
               && (dir_cache_lookup(&fake.volume, 30, "b", &e) != 0
                   || !(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "a", &e)
                        & DIR_CACHE_DID)
                   || !(dir_cache_lookup(&fake.volume, 31, "c", &e)
                        & DIR_CACHE_DID))) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A walk through folders dated later stores the answers behind them
 *
 * The second walk finds every folder dated later, which drops its children.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_folders_dated_later_keep_the_answers_behind_them(void)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_later = 4;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
            || did != 32
            || afp_fake_server_count(&fake, afpGetFileDirParms) != 6) {
        ret = 3;
    } else if (!(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "a", &e)
                 & DIR_CACHE_DID)
               || !(dir_cache_lookup(&fake.volume, 30, "b", &e)
                    & DIR_CACHE_DID)
               || !(dir_cache_lookup(&fake.volume, 31, "c", &e)
                    & DIR_CACHE_DID)) {
        ret = 4;
    } else if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
               || did != 32
               || afp_fake_server_count(&fake, afpGetFileDirParms) != 6) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A lookup answered without a node ID fails the walk
 *
 * The fifth answer, the second walk's lookup of b, carries no node ID.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_answer_without_a_node_id_fails_the_walk(void)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_no_id = 5;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (ret == 0
            && dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name)
            != -EIO) {
        ret = 3;
    } else if (ret == 0 && dir_cache_lookup(&fake.volume, 30, "b", &e) != 0) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A walk waits for every lookup it sent, those after a refused one too
 *
 * The server refuses the second walk's lookup of b and holds c's, whose
 * record lies on the walk's stack.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_walk_waits_for_every_lookup_it_sent(void)
{
    const struct timespec settle = { 0, 100000000L };
    struct afp_fake_server fake;
    struct walk_call walk;
    pthread_t thread;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpGetFileDirParms;
    fake.refuse_skip = 4;
    fake.hold = afpGetFileDirParms;
    fake.hold_skip = 5;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (walk_apart(&walk, &thread, &fake.volume, "/a/b/c/file") != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    } else if (ret == 0) {
        /* a's answer and b's refusal are in, and c's answer is held. */
        ring_await_out(fake.server, 1);
        nanosleep(&settle, NULL);

        if (__atomic_load_n(&walk.result, __ATOMIC_ACQUIRE) != 1) {
            ret = 7;
        }
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    /* c's answer was in when the walk returned. */
    if (ret == 0 && walk.out != 0) {
        ret = 5;
    } else if (ret == 0 && walk.result != -EACCES) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Start a server of a replay cache of two, with /a/b/c lapsed
 *
 * The server holds its answer to the first FPZzzzz until released.
 *
 * @param[out] fake  the fake server
 * @returns 0, 1 where the server did not start, or 2 where its session or
 *          the walk failed
 */
static int lapsed_at_a_cache_of_two(struct afp_fake_server *fake)
{
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    memset(fake, 0, sizeof(*fake));
    fake->hold = afpZzzzz;
    fake->replay_cache = 1;
    fake->replay_cache_size = 2;

    if (folders_start(fake) != 0) {
        return 1;
    }

    if (open_with_replay_cache(fake) != 0
            || dir_cache_resolve(&fake->volume, "/a/b/c/file", &did, name)
            != 0) {
        afp_fake_server_stop(fake);
        return 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;
    return 0;
}

/*!
 * @brief Whether the last three requests looked up a, b and c, one each
 *
 * @param[in,out] fake  the fake server
 * @returns 1 when they did, 0 otherwise
 */
static int walked_abc_last(struct afp_fake_server *fake)
{
    unsigned int n;
    pthread_mutex_lock(&fake->lock);
    n = fake->ncommands;
    pthread_mutex_unlock(&fake->lock);
    return n >= 3 && lookup_of(fake, n - 3, AFP_ROOT_DID, "a")
           && lookup_of(fake, n - 2, 30, "b")
           && lookup_of(fake, n - 1, 31, "c");
}

/* Lookups of names in directories on a thread of their own */
struct fetch_call {
    struct afp_volume *volume;
    struct afp_dirent entries[3];
    int results[3];
    int asked;
};

/*!
 * @brief Look up a, b and c, each in the folder before it, together
 *
 * @param[in,out] arg  the lookups, which receive their answers
 * @returns NULL
 */
static void *fetch_abc(void *arg)
{
    static const unsigned int dids[3] = { AFP_ROOT_DID, 30, 31 };
    static const char *const names[3] = { "a", "b", "c" };
    struct fetch_call *f = arg;
    f->asked = ll_fetch_entries(f->volume, dids, names, 3, f->entries,
                                f->results);
    return NULL;
}

/*!
 * @brief A lookup the ring has no place for waits for one
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_lookup_waits_for_a_place(void)
{
    struct afp_fake_server fake;
    struct fetch_call fetch;
    struct dsi_call other;
    pthread_t thread;
    uint64_t waits;
    int ret = lapsed_at_a_cache_of_two(&fake);

    if (ret != 0) {
        return ret;
    }

    memset(&fetch, 0, sizeof(fetch));
    fetch.volume = &fake.volume;
    fetch.asked = -1;
    waits = ring_place_waits(fake.server);

    if (ring_ask(fake.server, &other, afpZzzzz, DSI_REPLY_WAIT, NULL, NULL)
            != 0 || afp_fake_server_wait_held(&fake) != 0) {
        afp_fake_server_release(&fake);
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (pthread_create(&thread, NULL, fetch_abc, &fetch) != 0) {
        afp_fake_server_release(&fake);
        afpc_dsi_call_wait(fake.server, &other);
        afp_fake_server_stop(&fake);
        return 4;
    }

    ring_await_place_waits(fake.server, waits + 1);
    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (afpc_dsi_call_wait(fake.server, &other) != 0) {
        ret = 5;
    } else if (fetch.asked != 3 || fetch.results[0] != 0
               || fetch.results[1] != 0 || fetch.results[2] != 0
               || fetch.entries[0].cnid != 30 || fetch.entries[1].cnid != 31
               || fetch.entries[2].cnid != 32) {
        ret = 6;
    } else if (!walked_abc_last(&fake)) {
        ret = 7;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A walk that finds no place for a lookup waits for one
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_walk_waits_for_a_place(void)
{
    struct afp_fake_server fake;
    struct walk_call walk;
    struct dsi_call other;
    pthread_t thread;
    unsigned int before;
    uint64_t waits;
    int ret = lapsed_at_a_cache_of_two(&fake);

    if (ret != 0) {
        return ret;
    }

    before = afp_fake_server_count(&fake, afpGetFileDirParms);
    waits = ring_place_waits(fake.server);

    if (ring_ask(fake.server, &other, afpZzzzz, DSI_REPLY_WAIT, NULL, NULL)
            != 0 || afp_fake_server_wait_held(&fake) != 0) {
        afp_fake_server_release(&fake);
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (walk_apart(&walk, &thread, &fake.volume, "/a/b/c/file") != 0) {
        afp_fake_server_release(&fake);
        afpc_dsi_call_wait(fake.server, &other);
        afp_fake_server_stop(&fake);
        return 4;
    }

    ring_await_place_waits(fake.server, waits + 1);
    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (afpc_dsi_call_wait(fake.server, &other) != 0) {
        ret = 5;
    } else if (walk.result != 0 || walk.did != 32
               || afp_fake_server_count(&fake, afpGetFileDirParms)
               != before + 3U) {
        ret = 6;
    } else if (!walked_abc_last(&fake)) {
        ret = 7;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/* A walk behind two requests of its own thread, unanswered */
struct own_walk {
    struct afp_fake_server *fake;
    struct walk_call walk;
    int asked;     /*!< 1 once both requests are out */
    int answered;  /*!< 1 when both were answered once the walk ended */
};

/*!
 * @brief Send two FPZzzzz, walk /a/b/c/file, then wait for the two
 *
 * @param[in,out] arg  the walk, which receives the results
 * @returns NULL
 */
static void *walk_behind_own_requests(void *arg)
{
    struct own_walk *o = arg;
    struct afp_server *server = o->fake->server;
    struct dsi_call own[2];
    o->asked = ring_ask(server, &own[0], afpZzzzz, DSI_REPLY_WAIT, NULL,
                        NULL) == 0
               && ring_ask(server, &own[1], afpZzzzz, DSI_REPLY_WAIT, NULL,
                           NULL) == 0;

    if (!o->asked) {
        return NULL;
    }

    walk_path(&o->walk);
    o->answered = afpc_dsi_call_wait(server, &own[0]) == 0
                  && afpc_dsi_call_wait(server, &own[1]) == 0;
    return NULL;
}

/*!
 * @brief A walk's first lookup waits for a place its own thread holds
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_first_lookup_waits_for_its_threads_place(void)
{
    struct afp_fake_server fake;
    struct own_walk o;
    pthread_t thread;
    unsigned int before;
    uint64_t waits;
    int ret = lapsed_at_a_cache_of_two(&fake);

    if (ret != 0) {
        return ret;
    }

    before = afp_fake_server_count(&fake, afpGetFileDirParms);
    waits = ring_place_waits(fake.server);
    memset(&o, 0, sizeof(o));
    o.fake = &fake;
    o.walk.volume = &fake.volume;
    o.walk.path = "/a/b/c/file";
    o.walk.result = 1;

    if (pthread_create(&thread, NULL, walk_behind_own_requests, &o) != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    ring_await_place_waits(fake.server, waits + 1);
    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (!o.asked || !o.answered) {
        ret = 4;
    } else if (o.walk.result != 0 || o.walk.did != 32
               || afp_fake_server_count(&fake, afpGetFileDirParms)
               != before + 3U) {
        ret = 5;
    } else if (!walked_abc_last(&fake)) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/* The short names a reply of afpd's size, about 64 KiB, holds */
#define LISTING_AFPD_PAGE 2171

/*! A directory a listing case lists, and the requests it takes */
struct listing_case {
    /*! the directory's files */
    uint32_t entries;
    /*! the most short names a reply holds, or 0 for afpd's 64 KiB */
    uint16_t page;
    /*! the first file with a name of 100 bytes, or 0 */
    uint32_t longer;
    /*! the place of a file whose entry takes 1,200 bytes of a reply, or 0 */
    uint32_t fat;
    /*! the place of a name no reply lists, or 0 */
    uint32_t unlisted;
    /*! the first names deleted before the server reads the directory again */
    uint32_t gone;
    /*! the place of a second name of the first file's object, or 0 */
    uint32_t twin;
    /*! the place of a second object under the first file's name, or 0 */
    uint32_t same;
    /*! the entries a reply holds past those its request asks for */
    uint16_t over;
    /*! the entries the caller holds for the directory, or 0 for none */
    uint16_t counted;
    /*! the count the server gives when asked, or 0 for kFPObjectNotFound */
    uint16_t asked;
    /*! the requests the session's replay cache holds, or 0 for none */
    uint16_t room;
    /*! the FPEnumerateExt2, from 1, held until out requests are out, or 0 */
    uint8_t held;
    /*! the requests out while the server holds that one */
    uint8_t out;
    /*! 1 for a caller's request held until the listing waits for a place */
    int own;
    /*! the FPGetFileDirParms requests the listing takes */
    unsigned int params;
    /*! 1 to list the volume's root */
    int root;
    /*! 1 for a session of AFP 3.0 */
    int afp30;
    /*! the entries the first page ahead asks for, or 0 for no check */
    uint16_t stride;
    /*! the requests the listing takes */
    unsigned int requests;
};

/*!
 * @brief Give the cache the listed directory's record and its count
 *
 * @param[in,out] fake     the fake server
 * @param[in]     counted  the entries
 */
static void count_directory(struct afp_fake_server *fake, uint16_t counted)
{
    struct afp_dirent dir;
    memset(&dir, 0, sizeof(dir));
    dir.isdir = 1;
    dir.cnid = AFP_FAKE_SERVER_LISTED_DID;
    dir.parent_did = AFP_ROOT_DID;
    dir.offspring = counted;
    dir.valid = kFPNodeIDBit | kFPParentDirIDBit | kFPOffspringCountBit;
    dir_cache_upsert(&fake->volume, AFP_ROOT_DID, "dir", &dir,
                     dir_cache_changes(&fake->volume));
}

/*!
 * @brief Whether a listing asked the directory it lists for its count
 *
 * @param[in,out] fake  the fake server
 * @param[in]     did   the ID of the directory's parent
 * @param[in]     name  the directory's name there
 * @returns 1 when the server's first FPGetFileDirParms names that directory
 *          and asks for its offspring count and no file parameter, else 0
 */
static int count_asked_of(struct afp_fake_server *fake, uint32_t did,
                          const char *name)
{
    unsigned int n;
    pthread_mutex_lock(&fake->lock);
    n = fake->ncommands;
    pthread_mutex_unlock(&fake->lock);

    for (unsigned int i = 0; i < n; i++) {
        if (fake->commands[i] == afpGetFileDirParms) {
            const unsigned char *request = fake->requests[i];
            unsigned int dirbitmap = (unsigned int) request[10] << 8
                                     | request[11];
            return request[8] == 0 && request[9] == 0
                   && (dirbitmap & kFPOffspringCountBit)
                   && lookup_of(fake, i, did, name);
        }
    }

    return 0;
}

/*!
 * @brief Give the entries a listing's page asked for
 *
 * @param[in] fake  the fake server, stopped
 * @param[in] nth   the page, from 1, among the FPEnumerateExt2 received
 * @returns the page's request count, or 0 without such a page
 */
static unsigned int page_asked(const struct afp_fake_server *fake,
                               unsigned int nth)
{
    for (unsigned int i = 0; i < fake->ncommands; i++) {
        if (fake->commands[i] == afpEnumerateExt2 && --nth == 0) {
            uint16_t reqcount;
            memcpy(&reqcount, fake->requests[i] + 12, sizeof(reqcount));
            return ntohs(reqcount);
        }
    }

    return 0;
}

/*! A listing on a thread of its own, and its result. */
struct listing_call {
    struct afp_volume *volume;
    const char *name;  /*!< the listed directory's name in the root */
    struct afp_listing l;
    int held;  /*!< the entries the caller holds for the directory */
    int result;    /*!< the call's, 1 until it returns */
    uint64_t out;  /*!< the server's requests still out when it returned */
};

/*!
 * @brief List a directory in the fake server's root, on a thread of its own
 *
 * @param[in,out] arg  the listing, which receives the call's result and out
 * @returns NULL
 */
static void *list_directory(void *arg)
{
    struct listing_call *c = arg;
    __atomic_store_n(&c->result,
                     ll_readdir(c->volume, AFP_ROOT_DID, c->name, c->held,
                                &c->l), __ATOMIC_RELEASE);
    c->out = ring_out(c->volume->server);
    return NULL;
}

/*!
 * @brief A listing gives every entry once, in order, in the requests counted
 *
 * The server places each request as afpd up to 4.6.1 does.
 *
 * @param[in] c  the directory, the requests it takes and their stride
 * @returns 0, or the number of the step that failed
 */
static int utest_listing_is_whole_in_the_requests_counted(
    const struct listing_case *c)
{
    static struct afp_versions afp30 = { "AFP3.0", 30 };
    const uint32_t did = c->root ? AFP_ROOT_DID : AFP_FAKE_SERVER_LISTED_DID;
    const uint8_t command = c->afp30 ? afpEnumerateExt : afpEnumerateExt2;
    struct afp_fake_server fake;
    struct listing_call listing;
    struct dsi_call own;
    struct afp_dirent e;
    char name[101];
    pthread_t thread;
    uint64_t waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&listing, 0, sizeof(listing));
    fake.listing_entries = c->entries;
    fake.listing_page = c->page ? c->page : LISTING_AFPD_PAGE;
    fake.listing_long = c->longer;
    fake.listing_fat = c->fat;
    fake.listing_unlisted = c->unlisted;
    fake.listing_gone = c->gone;
    fake.listing_twin = c->twin;
    fake.listing_same = c->same;
    fake.listing_over = c->over;
    fake.listing_counted = c->asked;
    fake.replay_cache = c->room != 0;
    fake.replay_cache_size = c->room;

    if (c->own) {
        fake.hold = afpZzzzz;
    } else if (c->held) {
        fake.hold = command;
        fake.hold_skip = (uint8_t)(c->held - 1);
    }

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (c->room && open_with_replay_cache(&fake) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (c->afp30) {
        fake.server->using_version = &afp30;
    }

    waits = ring_place_waits(fake.server);

    if (c->own && (ring_ask(fake.server, &own, afpZzzzz, DSI_REPLY_WAIT, NULL,
                            NULL) != 0
                   || afp_fake_server_wait_held(&fake) != 0)) {
        afp_fake_server_release(&fake);
        afp_fake_server_stop(&fake);
        return 3;
    }

    listing.volume = &fake.volume;
    listing.name = c->root ? "" : "dir";
    listing.held = c->counted ? (int) c->counted : -1;
    listing.result = 1;

    if (pthread_create(&thread, NULL, list_directory, &listing) != 0) {
        afp_fake_server_release(&fake);
        afp_fake_server_stop(&fake);
        return 4;
    }

    if (c->own) {
        ring_await_place_waits(fake.server, waits + 1);
        afp_fake_server_release(&fake);
    } else if (c->held) {
        if (afp_fake_server_wait_held(&fake) != 0) {
            ret = 5;
        }

        ring_await_out(fake.server, c->out);

        /* The held request fills the ring: the next one waits for a place. */
        if (c->room && c->room < AFP_LISTING_PAGES) {
            ring_await_place_waits(fake.server, waits + 1);
        }

        afp_fake_server_release(&fake);
    }

    pthread_join(thread, NULL);

    if (c->own && afpc_dsi_call_wait(fake.server, &own) != 0) {
        ret = 6;
    }

    if (ret == 0 && listing.result != 0) {
        ret = 7;
    } else if (ret == 0 && listing.l.count != c->entries) {
        ret = 8;
    }

    for (uint32_t i = 0; ret == 0 && i < listing.l.count; i++) {
        const uint32_t named = i + 1 == c->same ? 1 : i + 1;
        afp_fake_server_listed_name(name, named,
                                    c->longer && named >= c->longer ? 100 : 6);

        if (strcmp(listing.l.pool + listing.l.entries[i].name_off, name) != 0) {
            ret = 9;
        }
    }

    if (ret == 0 && c->twin
            && listing.l.entries[c->twin - 1].cnid
            != listing.l.entries[0].cnid) {
        ret = 10;
    } else if (ret == 0 && c->same
               && listing.l.entries[c->same - 1].cnid
               == listing.l.entries[0].cnid) {
        ret = 10;
    }

    if (ret == 0
            && (afp_fake_server_count(&fake, command) != c->requests
                || (c->afp30
                    && afp_fake_server_count(&fake, afpEnumerateExt2) != 0))) {
        ret = 11;
    }

    /* The count is asked for once, beside the first page, or not at all. */
    if (ret == 0
            && afp_fake_server_count(&fake, afpGetFileDirParms) != c->params) {
        ret = 12;
    }

    /* The count asked for is the listed directory's, not its parent's. */
    if (ret == 0 && c->params
            && !count_asked_of(&fake, AFP_ROOT_DID, listing.name)) {
        ret = 13;
    }

    /* A ring smaller than the pages asked together makes a page wait. */
    if (ret == 0 && c->room && c->room < AFP_LISTING_PAGES
            && ring_place_waits(fake.server) == waits) {
        ret = 14;
    }

    /* The last entry joined the cache, for a listing it takes whole. */
    if (ret == 0 && c->entries <= DIR_CACHE_MAX_ENTRIES / 2
            && (!(dir_cache_lookup(&fake.volume, did, name, &e)
                  & DIR_CACHE_DID) || e.cnid != 1000U + c->entries)) {
        ret = 15;
    }

    afp_listing_free(&listing.l);
    afp_fake_server_stop(&fake);

    if (ret == 0 && c->stride && page_asked(&fake, 2) != c->stride) {
        ret = 16;
    }

    return ret;
}

/*!
 * @brief Pages ahead ask for the most of afpd's largest entries a reply holds
 *
 * The first page asks for more than a reply holds; the pages after it, for
 * 162, the most 402-byte entries a reply of about 64 KiB holds.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pages_ahead_ask_for_afpds_largest_entries(void)
{
    struct afp_fake_server fake;
    struct afp_listing l;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 3000;
    fake.listing_page = LISTING_AFPD_PAGE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ll_readdir(&fake.volume, AFP_ROOT_DID, "dir", 3000, &l) != 0
            || l.count != 3000) {
        ret = 2;
    }

    afp_listing_free(&l);
    afp_fake_server_stop(&fake);

    if (ret == 0
            && (page_asked(&fake, 1) != INT16_MAX || page_asked(&fake, 2) != 162
                || page_asked(&fake, 8) != 162 || page_asked(&fake, 9) != 0)) {
        ret = 3;
    }

    return ret;
}

/*!
 * @brief A listing after the client's change in a directory asks for the count
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_listing_asks_for_a_count_the_cache_lost(void)
{
    struct afp_fake_server fake;
    struct afp_listing l;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 5000;
    fake.listing_page = LISTING_AFPD_PAGE;
    fake.listing_counted = 5000;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    count_directory(&fake, 5000);

    if (ml_list_directory(&fake.volume, "/dir", &l) != 0 || l.count != 5000
            || afp_fake_server_count(&fake, afpGetFileDirParms) != 0
            || afp_fake_server_count(&fake, afpEnumerateExt2) != 20) {
        ret = 2;
    }

    afp_listing_free(&l);
    dir_cache_remove(&fake.volume, AFP_FAKE_SERVER_LISTED_DID, "removed");

    if (ret == 0
            && (ml_list_directory(&fake.volume, "/dir", &l) != 0
                || l.count != 5000
                || afp_fake_server_count(&fake, afpGetFileDirParms) != 1
                || afp_fake_server_count(&fake, afpEnumerateExt2) != 40)) {
        ret = 3;
    }

    afp_listing_free(&l);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A page asked for ahead that a removal overtook stores no entry
 *
 * The server holds the fifth page, from e02658, across the removal.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_overtaken_page_is_not_stored(void)
{
    struct afp_fake_server fake;
    struct listing_call listing;
    struct afp_dirent e;
    const struct timespec pause = { 0, 1000000L };
    pthread_t thread;
    uint64_t turn;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&listing, 0, sizeof(listing));
    fake.listing_entries = 4000;
    fake.listing_page = LISTING_AFPD_PAGE;
    fake.hold = afpEnumerateExt2;
    fake.hold_skip = 4;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    listing.volume = &fake.volume;
    listing.name = "dir";
    listing.held = 4000;
    listing.result = 1;
    turn = ring_tail(fake.server);

    if (pthread_create(&thread, NULL, list_directory, &listing) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    /* The removal comes once the first page and the thirteen ahead have
     * gone, every page's stamp taken before its ask. */
    while (ring_tail(fake.server) - turn < 14) {
        nanosleep(&pause, NULL);
    }

    dir_cache_remove(&fake.volume, AFP_FAKE_SERVER_LISTED_DID, "elsewhere");
    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && (listing.result != 0 || listing.l.count != 4000)) {
        ret = 4;
    } else if (ret == 0
               && (!(dir_cache_lookup(&fake.volume,
                                      AFP_FAKE_SERVER_LISTED_DID, "e01000",
                                      &e) & DIR_CACHE_DID)
                   || dir_cache_lookup(&fake.volume, AFP_FAKE_SERVER_LISTED_DID,
                                       "e02700", &e) != 0
                   || dir_cache_lookup(&fake.volume, AFP_FAKE_SERVER_LISTED_DID,
                                       "e03500", &e) != 0)) {
        ret = 5;
    }

    afp_listing_free(&listing.l);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A listing that fails with pages still out gives them up
 *
 * The server refuses the second page ahead and holds the fourth.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_failed_listing_gives_up_its_pages(void)
{
    struct afp_fake_server fake;
    struct afp_listing l;
    struct dsi_watch watch;
    int rc;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 4000;
    fake.listing_page = LISTING_AFPD_PAGE;
    fake.refuse = afpEnumerateExt2;
    fake.refuse_skip = 2;
    fake.hold = afpEnumerateExt2;
    fake.hold_skip = 4;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ll_readdir(&fake.volume, AFP_ROOT_DID, "dir", 4000, &l);
    afpc_dsi_watch(fake.server, &watch);

    /* No slot still out holds a call into the freed listing. */
    if (rc != -EACCES || l.count != 0 || !watch.head
            || ring_called(fake.server) != 0) {
        printf("# result %d, %u entries, head %d, %u holding a call\n", rc,
               (unsigned int) l.count, watch.head, ring_called(fake.server));
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    afp_fake_server_release(&fake);
    ring_await_out(fake.server, 0);
    afp_fake_server_stop(&fake);
    afp_listing_free(&l);

    /* The first page and the thirteen ahead had gone. */
    if (ret == 0 && afp_fake_server_received(&fake, afpEnumerateExt2) != 14) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A refused first page waits for the count asked behind it
 *
 * The held count's record lies on the listing's stack.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_first_page_waits_for_its_count(void)
{
    const struct timespec settle = { 0, 100000000L };
    struct afp_fake_server fake;
    struct listing_call listing;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&listing, 0, sizeof(listing));
    fake.listing_entries = 300;
    fake.listing_page = LISTING_AFPD_PAGE;
    fake.listing_counted = 300;
    fake.refuse = afpEnumerateExt2;
    fake.hold = afpGetFileDirParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    listing.volume = &fake.volume;
    listing.name = "dir";
    listing.held = -1;
    listing.result = 1;

    if (pthread_create(&thread, NULL, list_directory, &listing) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else {
        /* The page's refusal is in, and the count's answer is held. */
        ring_await_out(fake.server, 1);
        nanosleep(&settle, NULL);

        if (__atomic_load_n(&listing.result, __ATOMIC_ACQUIRE) != 1) {
            ret = 6;
        }
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    /* The count's answer was in when the listing returned. */
    if (ret == 0 && listing.out != 0) {
        ret = 4;
    } else if (ret == 0 && listing.result != -EACCES) {
        ret = 5;
    }

    afp_listing_free(&listing.l);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read-only filesystem's refusals give EROFS
 *
 * An open for writing, a mkdir, a delete and a length change refused with
 * kFPVolLocked each fail with EROFS.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_only_refusals_give_erofs(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.read_only = 1;
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_truncate(&fake.volume, "/file", 100) != -EROFS) {
        ret = 2;
    } else if (ml_mkdir(&fake.volume, "/sub", 0755) != -EROFS) {
        ret = 3;
    } else if (ml_unlink(&fake.volume, "/file") != -EROFS) {
        ret = 4;
    } else if (ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 5;
    } else if (ll_setfork_size(&fake.volume, fp, 100) != EROFS) {
        ret = 6;
    }

    if (fp) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A volume the client knows is read-only refuses changes with EROFS
 *
 * Nothing goes to the server.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_only_volume_refuses_changes(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    char finderinfo[32] = { 0 };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.attributes = kReadOnly;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_creat(&fake.volume, "/file", 0644, NULL) != -EROFS) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/file", O_WRONLY, &fp) != -EROFS) {
        ret = 3;
    } else if (ml_truncate(&fake.volume, "/file", 0) != -EROFS) {
        ret = 4;
    } else if (ml_chmod(&fake.volume, "/file", 0600) != -EROFS) {
        ret = 5;
    } else if (ml_unlink(&fake.volume, "/file") != -EROFS) {
        ret = 6;
    } else if (ml_mkdir(&fake.volume, "/sub", 0755) != -EROFS) {
        ret = 7;
    } else if (ml_rmdir(&fake.volume, "/sub") != -EROFS) {
        ret = 8;
    } else if (ml_setxattr(&fake.volume, "/file", "user.k", "v", 1, 0)
               != -EROFS) {
        ret = 9;
    } else if (ml_removexattr(&fake.volume, "/file", "user.k") != -EROFS) {
        ret = 10;
    } else if (ml_setfinderinfo(&fake.volume, "/file", finderinfo,
                                sizeof(finderinfo)) != -EROFS) {
        ret = 11;
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    return fake.ncommands == 0 ? 0 : 12;
}

/*!
 * @brief A length change on a suspended session fails without a request
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_length_change_on_a_suspended_session_fails(void)
{
    struct afp_fake_server fake;
    struct afp_file_info fork;
    int rc;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->connect_state = SERVER_STATE_DISCONNECTED;
    afpc_dsi_store_suspended(fake.server);
    memset(&fork, 0, sizeof(fork));
    fork.forkid = 1;
    rc = ll_setfork_size(&fake.volume, &fork, 100);
    afp_fake_server_stop(&fake);

    if (rc != EIO) {
        return 2;
    }

    return fake.ncommands == 0 ? 0 : 3;
}

/*!
 * @brief A time set sends one FPSetFileDirParms
 *
 * On a suspended session it fails.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_time_set_sends_one_request(void)
{
    struct afp_fake_server fake;
    struct utimbuf times = { 1000000000, 1000000000 };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_utime(&fake.volume, "/file", &times) != 0) {
        ret = 2;
    } else if (fake.ncommands != 1
               || fake.commands[0] != afpSetFileDirParms) {
        ret = 3;
    } else {
        fake.server->connect_state = SERVER_STATE_DISCONNECTED;
        afpc_dsi_store_suspended(fake.server);

        if (ml_utime(&fake.volume, "/file", &times) != -EIO) {
            ret = 4;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A time set refused with kFPVolLocked fails with EROFS
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_only_time_set_gives_erofs(void)
{
    struct afp_fake_server fake;
    struct utimbuf times = { 1000000000, 1000000000 };
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.read_only = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_utime(&fake.volume, "/file", &times);
    afp_fake_server_stop(&fake);
    return rc == -EROFS ? 0 : 2;
}

/*!
 * @brief Without the common mapping a change of owner takes no request
 *
 * Not even its directory's lookup goes out: the owner every file shows
 * changes nothing, and another is EPERM.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_owner_change_without_common_mapping_sends_nothing(void)
{
    struct afp_fake_server fake;
    uid_t shown;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    shown = fake.server->passwd.pw_uid;

    if (ml_setattr(&fake.volume, "/dir/file", ML_SET_UID, 0, shown,
                   (gid_t) -1, 0) != 0) {
        ret = 2;
    } else if (ml_setattr(&fake.volume, "/dir/file", ML_SET_UID, 0,
                          shown + 1, (gid_t) -1, 0) != -EPERM) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    return fake.ncommands == 0 ? 0 : 4;
}

/*!
 * @brief A mode change refused with a time asked sends the time alone
 *
 * The call returns the time's refusal, or EPERM once the time is set.
 *
 * @param[in] time_refused  whether the server refuses the time too
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_mode_sends_the_time_alone(int time_refused)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.refuse = time_refused ? afpSetFileDirParms : 0;
    fake.refuse_privs = 1;
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_setattr(&fake.volume, "/file", ML_SET_MODE | ML_SET_MTIME, 0600,
                    0, 0, 1000000000);
    afp_fake_server_stop(&fake);

    if (rc != (time_refused ? -EACCES : -EPERM)) {
        return 2;
    }

    /* The time alone is the request less the privileges' 16 bytes. */
    return fake.ncommands == 3 && fake.commands[2] == afpSetFileDirParms
           && fake.lengths[1] - fake.lengths[2] == 16 ? 0 : 3;
}

/*!
 * @brief A comment's write sends the bytes written
 *
 * What follows them in the buffer stays out of the request.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_write_sends_the_bytes_written(void)
{
    struct afp_fake_server fake;
    struct afp_file_info comment;
    size_t written = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.dtrefnum = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    memset(&comment, 0, sizeof(comment));
    comment.resource = AFP_META_COMMENT;
    comment.did = 2;
    memcpy(comment.basename, "file", sizeof("file"));

    if (appledouble_write(&fake.volume, &comment, "hi", 2, 0, &written)
            != 1) {
        ret = 2;
    } else if (appledouble_write(&fake.volume, &comment, "hi there", 2, 0,
                                 &written) != 1) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    /* Each write reads the comment it changes first. */
    if (written != 2 || fake.ncommands != 4
            || fake.commands[3] != afpAddComment) {
        return 4;
    }

    return fake.lengths[1] == fake.lengths[3] ? 0 : 5;
}

/*!
 * @brief Write a comment pseudo-file on a fake server whose comment is text
 *
 * @param[in,out] fake     the zeroed server, and afterwards the stopped
 *                         server with its comment
 * @param[in]     text     the comment the server starts with, or NULL
 * @param[in]     data     bytes to write, or NULL to truncate
 * @param[in]     size     length of data, or the length to truncate to
 * @param[in]     offset   offset of the write
 * @param[out]    written  bytes written
 * @returns the write's or the truncation's result, or 2 when the server
 *          cannot start
 */
static int change_comment(struct afp_fake_server *fake, const char *text,
                          const char *data, size_t size, off_t offset,
                          size_t *written)
{
    struct afp_file_info comment;
    int rc;
    fake->volume.dtrefnum = 1;

    if (text) {
        fake->comment_len = (uint8_t) strlen(text);
        memcpy(fake->comment, text, fake->comment_len);
    }

    if (afp_fake_server_start(fake) != 0) {
        return 2;
    }

    memset(&comment, 0, sizeof(comment));
    comment.resource = AFP_META_COMMENT;
    comment.did = 2;
    memcpy(comment.basename, "file", sizeof("file"));
    rc = data ? appledouble_write(&fake->volume, &comment, data, size, offset,
                                  written)
         : ml_ftruncate(&fake->volume, &comment, (off_t) size);
    afp_fake_server_stop(fake);
    return rc;
}

/*!
 * @brief A comment's write at an offset keeps the bytes before it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_write_at_an_offset_keeps_the_start(void)
{
    struct afp_fake_server fake;
    size_t written = 0;
    memset(&fake, 0, sizeof(fake));

    if (change_comment(&fake, "line1\n", "line2\n", 6, 6, &written) != 1
            || written != 6) {
        return 2;
    }

    return fake.comment_len == 12
           && memcmp(fake.comment, "line1\nline2\n", 12) == 0 ? 0 : 3;
}

/*!
 * @brief A comment's truncation sends the comment's first bytes
 *
 * A truncation to nothing empties the comment.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_truncation_sends_the_start(void)
{
    struct afp_fake_server fake;
    size_t written = 0;
    memset(&fake, 0, sizeof(fake));

    if (change_comment(&fake, "line1\nline2\n", NULL, 5, 0, &written) != 0
            || fake.comment_len != 5 || memcmp(fake.comment, "line1", 5) != 0) {
        return 2;
    }

    memset(&fake, 0, sizeof(fake));

    if (change_comment(&fake, "line1\n", NULL, 0, 0, &written) != 0) {
        return 3;
    }

    return fake.comment_len == 0 ? 0 : 4;
}

/*!
 * @brief A comment's truncation goes to the server at the read's length
 *
 * afpd answers 128 bytes of a longer comment.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_truncation_to_the_read_length_is_sent(void)
{
    struct afp_fake_server fake;
    char text[161];
    size_t written = 0;
    memset(text, 'c', sizeof(text) - 1U);
    text[sizeof(text) - 1U] = '\0';
    memset(&fake, 0, sizeof(fake));

    if (change_comment(&fake, text, NULL, 128, 0, &written) != 0) {
        return 2;
    }

    return fake.comment_len == 128 ? 0 : 3;
}

/*!
 * @brief A comment's write stops at the 199 bytes AFP stores
 *
 * One that starts there fails with EFBIG.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_write_stops_at_its_limit(void)
{
    struct afp_fake_server fake;
    char data[240];
    size_t written = 0;
    memset(data, 'c', sizeof(data));
    memset(&fake, 0, sizeof(fake));

    if (change_comment(&fake, NULL, data, sizeof(data), 0, &written) != 1
            || written != 199 || fake.comment_len != 199) {
        return 2;
    }

    memset(&fake, 0, sizeof(fake));
    return change_comment(&fake, NULL, data, 1, 199, &written) == -EFBIG
           ? 0 : 3;
}

/*!
 * @brief A comment's write sends no more of a longer comment than AFP stores
 *
 * A server other than afpd can answer all of a comment it keeps.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_write_keeps_to_its_limit(void)
{
    struct afp_fake_server fake;
    char text[221];
    size_t written = 0;
    memset(text, 'c', sizeof(text) - 1U);
    text[sizeof(text) - 1U] = '\0';
    memset(&fake, 0, sizeof(fake));
    fake.whole_comment = 1;

    if (change_comment(&fake, text, "x", 1, 0, &written) != 1
            || written != 1) {
        return 2;
    }

    return fake.comment_len == 199 && fake.comment[0] == 'x' ? 0 : 3;
}

/*!
 * @brief An AFP 2 read past 2 GiB asks the fork's length
 *
 * The handle's length would end the file, which another client can grow
 * past the length the open read.
 *
 * @param[in] resource  whether the fork is the resource fork
 * @returns 0, or the number of the step that failed
 */
static int utest_afp2_read_past_the_bound_asks_the_length(int resource)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    struct afp_file_info fork;
    uint32_t *length;
    char buf[16];
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&fork, 0, sizeof(fork));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_NO_LOCKING;
    fake.file_params = 1;
    length = resource ? &fake.resource_length : &fake.data_length;
    *length = (uint32_t) INT32_MAX + 1 + sizeof(buf);

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->using_version = &afp22;
    fake.server->quantum = 65536;
    fork.forkid = AFP_FAKE_SERVER_FORK;
    fork.did = AFP_ROOT_DID;
    fork.resource = resource ? AFP_META_RESOURCE : 0;
    memcpy(fork.basename, "file", sizeof("file"));
    fork.size = (uint64_t) INT32_MAX + 1;

    if (ll_read(&fake.volume, buf, sizeof(buf), (off_t) INT32_MAX + 1, &fork,
                &eof) != -EOVERFLOW || eof) {
        ret = 2;
    } else {
        *length = (uint32_t) INT32_MAX + 1;

        if (ll_read(&fake.volume, buf, sizeof(buf), (off_t) INT32_MAX + 1,
                    &fork, &eof) != 0 || !eof) {
            ret = 3;
        }
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    return fake.ncommands == 2 && fake.commands[0] == afpGetFileDirParms
           && fake.commands[1] == afpGetFileDirParms ? 0 : 4;
}

/*!
 * @brief An AFP 2 read past a fork of 4 GiB or more fails with EOVERFLOW
 *
 * afpd answers 0xFFFFFFFF as the length of such a fork.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_afp2_read_past_a_saturated_length_overflows(void)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    struct afp_file_info fork;
    char buf[16];
    int eof = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    memset(&fork, 0, sizeof(fork));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_NO_LOCKING;
    fake.file_params = 1;
    fake.data_length = UINT32_MAX;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->using_version = &afp22;
    fake.server->quantum = 65536;
    fork.forkid = AFP_FAKE_SERVER_FORK;
    fork.did = AFP_ROOT_DID;
    memcpy(fork.basename, "file", sizeof("file"));
    fork.size = UINT32_MAX;
    rc = ll_read(&fake.volume, buf, sizeof(buf), (off_t) UINT32_MAX, &fork,
                 &eof);
    afp_fake_server_stop(&fake);
    return rc == -EOVERFLOW && !eof ? 0 : 2;
}

/*!
 * @brief An AFP 2 open of a directory fails with EISDIR
 *
 * No fork open goes out.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_afp2_open_of_a_directory_fails_with_eisdir(void)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_dir = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->using_version = &afp22;
    rc = ml_open(&fake.volume, "/dir", O_RDONLY, &fp);

    if (rc == 0) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return rc == -EISDIR && fake.ncommands == 1 ? 0 : 2;
}

/*!
 * @brief An AFP 2 lookup of the root alone names the volume in directory 1
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_afp2_root_is_the_volume_in_directory_1(void)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    struct stat st;
    uint32_t did;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_dir = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->using_version = &afp22;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fake.volume.path_encoding = kFPLongName;
    snprintf(fake.volume.volume_name, sizeof(fake.volume.volume_name), "vol");
    rc = getattr_path(&fake.volume, "/", &st);

    if (rc == 0) {
        rc = getattr_path(&fake.volume, "/file", &st);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0 || fake.ncommands != 2
            || fake.commands[0] != afpGetFileDirParms
            || fake.commands[1] != afpGetFileDirParms) {
        return 2;
    }

    memcpy(&did, fake.requests[0] + 4, sizeof(did));

    if (ntohl(did) != 1 || fake.requests[0][12] != kFPLongName
            || fake.requests[0][13] != 3
            || memcmp(fake.requests[0] + 14, "vol", 3) != 0) {
        return 3;
    }

    memcpy(&did, fake.requests[1] + 4, sizeof(did));
    return ntohl(did) == AFP_ROOT_DID && fake.requests[1][12] == kFPLongName
           && fake.requests[1][13] == 4
           && memcmp(fake.requests[1] + 14, "file", 4) == 0 ? 0 : 4;
}

/*!
 * @brief A name's length counts in the volume's encoding
 *
 * On AFP 2 a name of 28 Mac Roman bytes, 34 in UTF-8, is within the 31
 * bytes a name holds: mkdir and rmdir of it go to the server.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_name_length_counts_in_the_volume_encoding(void)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    static const char path[] = "/\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"
                               "\xc3\xa9" "abcdefghijklmnopqrstuv";
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_dir = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->using_version = &afp22;
    fake.volume.path_encoding = kFPLongName;

    if (ml_mkdir(&fake.volume, path, 0755) != 0) {
        ret = 2;
    } else if (ml_rmdir(&fake.volume, path) != 0) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A locked file's refusals give EPERM
 *
 * afpd refuses the delete and a write open of a file the Finder locks with
 * kFPObjectLocked.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_locked_file_refusals_give_eperm(void)
{
    static const uint8_t refused[] = { afpDelete, afpOpenFork };

    for (size_t i = 0; i < sizeof(refused); i++) {
        struct afp_fake_server fake;
        struct afp_file_info *fp = NULL;
        int rc;
        memset(&fake, 0, sizeof(fake));
        fake.refuse = refused[i];
        fake.refusal = kFPObjectLocked;
        fake.file_params = 1;

        if (afp_fake_server_start(&fake) != 0) {
            return 1;
        }

        rc = refused[i] == afpDelete ? ml_unlink(&fake.volume, "/file")
             : ml_open(&fake.volume, "/file", O_WRONLY, &fp);
        afp_fake_server_stop(&fake);

        if (rc != -EPERM) {
            return 2 + (int) i;
        }
    }

    return 0;
}

/*!
 * @brief A mode the server does not set sends the time asked alone
 *
 * The call returns ENOSYS once the time is set.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unset_mode_sends_the_time_alone(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.refuse_privs = 1;
    fake.refusal = kFPBitmapErr;
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_setattr(&fake.volume, "/file", ML_SET_MODE | ML_SET_MTIME, 0600,
                    0, 0, 1000000000);
    afp_fake_server_stop(&fake);

    if (rc != -ENOSYS) {
        return 2;
    }

    /* The time alone is the request less the privileges' 16 bytes. */
    return fake.ncommands == 3 && fake.commands[2] == afpSetFileDirParms
           && fake.lengths[1] - fake.lengths[2] == 16 ? 0 : 3;
}

/*!
 * @brief A negative length fails with EINVAL without a request
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_negative_length_fails_with_einval(void)
{
    struct afp_fake_server fake;
    struct afp_file_info fork;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&fork, 0, sizeof(fork));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fork.forkid = AFP_FAKE_SERVER_FORK;

    if (ml_truncate(&fake.volume, "/file", -1) != -EINVAL) {
        ret = 2;
    } else if (ml_ftruncate(&fake.volume, &fork, -1) != -EINVAL) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    return fake.ncommands == 0 ? 0 : 4;
}

/*!
 * @brief The comment pseudo-file of a file without a comment is empty
 *
 * A truncation of a comment to nothing leaves it so.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_of_a_file_without_one_is_empty(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    char buf[16];
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.volume.dtrefnum = 1;
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (appledouble_getattr(&fake.volume, "/.AppleDouble/file.comment", &st)
            != 1 || !S_ISREG(st.st_mode) || st.st_size != 0) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/.AppleDouble/file.comment", O_RDONLY,
                       &fp) != 0) {
        ret = 3;
    } else if (ml_read(&fake.volume, buf, sizeof(buf), 0, fp, &eof) != 0
               || !eof) {
        ret = 4;
    }

    if (fp) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A directory's Finder information pseudo-file is a regular file
 *
 * The directory has no resource fork to show.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_directory_finder_info_is_a_regular_file(void)
{
    struct afp_fake_server fake;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE
                              | VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.file_params = 1;
    fake.params_dir = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (appledouble_getattr(&fake.volume, "/.AppleDouble/dir.finderinfo",
                            &st) != 1 || !S_ISREG(st.st_mode)) {
        ret = 2;
    } else if (appledouble_getattr(&fake.volume, "/.AppleDouble/dir", &st)
               != -ENOENT) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Give the started fake server a machine type and identify it
 *
 * @param[in,out] fake          the fake server
 * @param[in]     machine_type  the type, such as Netatalk4.2.3
 */
static void identify_as(struct afp_fake_server *fake, const char *machine_type)
{
    snprintf(fake->server->machine_type, sizeof(fake->server->machine_type),
             "%s", machine_type);
    afp_server_identify(fake->server);
}

/*!
 * @brief A request that sets a mode on Netatalk carries ids of -1
 *
 * @param[in] created  whether the mode is a new file's, or a change
 * @returns 0, or the number of the step that failed
 */
static int utest_mode_requests_carry_unset_ids(int created)
{
    struct afp_fake_server fake;
    unsigned char made = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");

    if (created) {
        rc = ml_creat(&fake.volume, "/file", 0640, &made);
        ml_set_created_mode(&fake.volume, "/file", 0640, 0);
    } else {
        rc = ml_chmod(&fake.volume, "/file", 0600);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0 || (created && !made)) {
        return 2;
    }

    return (fake.set_bitmap & kFPUnixPrivsBit) && fake.set_uid == UINT32_MAX
           && fake.set_gid == UINT32_MAX ? 0 : 3;
}

/*!
 * @brief A set-ID file keeps its owner without a request
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_set_id_file_keeps_its_owner(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fake.file_params = 1;
    fake.params_mode = 0104755;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_setattr(&fake.volume, "/file", ML_SET_UID, 0, 1001, (gid_t) -1,
                    0);
    afp_fake_server_stop(&fake);

    if (rc != -EPERM) {
        return 2;
    }

    return fake.ncommands == 1 && fake.commands[0] == afpGetFileDirParms
           ? 0 : 3;
}

/*!
 * @brief Netatalk 2 reads back a directory's special bit it kept
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_netatalk2_directory_special_bit_is_read_back(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;
    fake.params_dir = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk2.4.10");
    rc = ml_chmod(&fake.volume, "/dir", 041755);
    afp_fake_server_stop(&fake);

    if (rc != -EPERM) {
        return 2;
    }

    return fake.ncommands == 3 && fake.commands[2] == afpGetFileDirParms
           ? 0 : 3;
}

/*!
 * @brief A mode change carries no time the server would misplace
 *
 * @param[in] variant  1 for an unset date, 2 for one before 1970, 3 for a
 *                     symlink's
 * @returns 0, or the number of the step that failed
 */
static int utest_misplaced_time_is_not_carried(int variant)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;

    if (variant == 1) {
        fake.params_date = htonl(UINT32_C(0x80000000));
    } else if (variant == 2) {
        fake.params_date = htonl((uint32_t) - (AD_DATE_DELTA + 1));
    } else {
        fake.params_mode = 0120777;
    }

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_chmod(&fake.volume, "/file", 0600);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return (fake.set_bitmap & kFPUnixPrivsBit)
           && !(fake.set_bitmap & kFPModDateBit) ? 0 : 3;
}

/*!
 * @brief A pseudo-file's create sends nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pseudo_file_create_sends_nothing(void)
{
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_creat(&fake.volume, "/dir/.AppleDouble/file.comment", 0644, NULL)
            != 0) {
        ret = 2;
    } else if (ml_creat(&fake.volume, "/dir/.AppleDouble/file.finderinfo",
                        0644, NULL) != 0) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    return fake.ncommands == 0 ? 0 : 4;
}

/*!
 * @brief The server icon opens for reading alone
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_server_icon_opens_read_only(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/.servericon", O_WRONLY, &fp) != -EPERM) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/.servericon", O_RDONLY | O_TRUNC, &fp)
               != -EPERM) {
        ret = 3;
    } else if (ml_open(&fake.volume, "/.servericon", O_RDONLY, &fp) != 0) {
        ret = 4;
    }

    if (fp) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A comment reads from the offset asked, as often as asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_reads_at_an_offset(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    char buf[16];
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fake.volume.dtrefnum = 1;
    fake.comment_len = 12;
    memcpy(fake.comment, "line1\nline2\n", 12);

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/.AppleDouble/file.comment", O_RDONLY, &fp)
            != 0) {
        ret = 2;
    } else if (ml_read(&fake.volume, buf, sizeof(buf), 6, fp, &eof) != 6
               || !eof || memcmp(buf, "line2\n", 6) != 0) {
        ret = 3;
    } else if (ml_read(&fake.volume, buf, 5, 0, fp, &eof) != 5 || eof
               || memcmp(buf, "line1", 5) != 0) {
        ret = 4;
    }

    if (fp) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A comment's read of a file that is gone fails with ENOENT
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_read_of_a_gone_file_fails(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    char buf[16];
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fake.volume.dtrefnum = 1;
    fake.refuse = afpGetComment;
    fake.refusal = kFPObjectNotFound;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/.AppleDouble/file.comment", O_RDONLY, &fp)
            != 0) {
        ret = 2;
    } else if (ml_read(&fake.volume, buf, sizeof(buf), 0, fp, &eof)
               != -ENOENT) {
        ret = 3;
    }

    if (fp) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A file's owner change on Netatalk carries the group as -1
 *
 * A fake that keeps the owner fails the read-back; one that applies the ids
 * passes it, as the group it answers is the -1 sent and goes uncompared.
 *
 * @param[in] applied  whether the fake applies the ids it is sent
 * @returns 0, or the number of the step that failed
 */
static int utest_owner_change_carries_the_group_as_unset(int applied)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fake.file_params = 1;
    fake.echo_ids = applied ? 1 : 0;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    rc = ml_setattr(&fake.volume, "/file", ML_SET_UID, 0, 1001, (gid_t) -1,
                    0);
    afp_fake_server_stop(&fake);

    if (rc != (applied ? 0 : -EPERM)) {
        return 2;
    }

    return (fake.set_bitmap & kFPUnixPrivsBit) && fake.set_uid == 1001
           && fake.set_gid == UINT32_MAX ? 0 : 3;
}

/*!
 * @brief A delete measures the name before it looks anything up
 *
 * On AFP 2 a name of 40 bytes is past the 31 a name holds.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_delete_measures_the_name_first(void)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    char path[42];
    int rc;
    memset(&fake, 0, sizeof(fake));
    memset(path, 'a', sizeof(path) - 1);
    path[0] = '/';
    path[sizeof(path) - 1] = '\0';

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->using_version = &afp22;
    fake.volume.path_encoding = kFPLongName;
    rc = ml_unlink(&fake.volume, path);
    afp_fake_server_stop(&fake);

    if (rc != -ENAMETOOLONG) {
        return 2;
    }

    return fake.ncommands == 0 ? 0 : 3;
}

/*!
 * @brief A comment's truncation by path and its O_TRUNC open reach the server
 *
 * @param[in] trunc_open  whether to open with O_TRUNC, or truncate to 5
 * @returns 0, or the number of the step that failed
 */
static int utest_comment_path_changes_reach_the_server(int trunc_open)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fake.volume.dtrefnum = 1;
    fake.comment_len = 12;
    memcpy(fake.comment, "line1\nline2\n", 12);

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = trunc_open ? ml_open(&fake.volume, "/.AppleDouble/file.comment",
                              O_WRONLY | O_TRUNC, &fp)
         : ml_truncate(&fake.volume, "/.AppleDouble/file.comment", 5);

    if (fp) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return fake.comment_len == (trunc_open ? 0 : 5) ? 0 : 3;
}

/*!
 * @brief A lookup the server refuses fails the file's pseudo-files
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_lookup_fails_the_pseudo_files(void)
{
    struct afp_fake_server fake;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fake.refuse = afpGetFileDirParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (appledouble_getattr(&fake.volume, "/.AppleDouble/file", &st)
            != -EACCES) {
        ret = 2;
    } else if (appledouble_getattr(&fake.volume,
                                   "/.AppleDouble/file.finderinfo", &st)
               != -EACCES) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A pseudo-file's name goes to the server in the volume's encoding
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pseudo_file_name_takes_the_volume_encoding(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.volume.path_encoding = kFPLongName;

    if (ml_open(&fake.volume, "/.AppleDouble/caf\xc3\xa9.finderinfo",
                O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (strcmp(fp->basename, "caf\x8e") != 0) {
        ret = 3;
    }

    if (fp) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read-only filesystem's refusal of Finder information is EROFS
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_only_finder_info_change_gives_erofs(void)
{
    struct afp_fake_server fake;
    struct afp_file_info info;
    size_t written = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.read_only = 1;
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    memset(&info, 0, sizeof(info));
    info.resource = AFP_META_FINDERINFO;
    info.did = 2;
    memcpy(info.basename, "file", sizeof("file"));
    rc = appledouble_write(&fake.volume, &info, "TEXTttxt", 8, 0, &written);
    afp_fake_server_stop(&fake);
    return rc == -EROFS ? 0 : 2;
}

/*!
 * @brief Finder information that makes a file a symlink sends no time
 *
 * afpd would set the time on the link's target.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_symlink_finder_info_sends_no_time(void)
{
    struct afp_fake_server fake;
    struct afp_file_info info;
    size_t written = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    memset(&info, 0, sizeof(info));
    info.resource = AFP_META_FINDERINFO;
    info.did = 2;
    memcpy(info.basename, "file", sizeof("file"));

    if (appledouble_write(&fake.volume, &info, "TEXTttxt", 8, 0, &written)
            != 1) {
        ret = 2;
    } else if (appledouble_write(&fake.volume, &info, "slnkrhap", 8, 0,
                                 &written) != 1) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    /* The time is four bytes of a set's request. */
    return fake.ncommands == 4 && fake.commands[3] == afpSetFileDirParms
           && fake.lengths[1] - fake.lengths[3] == 4 ? 0 : 4;
}

/*!
 * @brief An open the server answers with kFPParamErr fails with EIO
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_answered_param_error_fails_with_eio(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.refuse = afpOpenFork;
    fake.refusal = kFPParamErr;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/file", O_RDONLY, &fp);
    afp_fake_server_stop(&fake);
    return rc == -EIO && fp == NULL ? 0 : 2;
}

/*!
 * @brief A fork's record without a fork leaves the list at its close
 *
 * A server that answers an open with fork 0 lists such a record, which its
 * owner frees once the close returns.
 *
 * @param[in] resource  1 for a resource fork's record, 0 for a data fork's
 * @returns 0, or the number of the step that failed
 */
static int utest_forkless_close_unlists_it(int resource)
{
    struct afp_fake_server fake;
    struct afp_file_info *fork;
    int listed;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if ((fork = fork_record_new()) == NULL) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    fork->resource = resource ? AFP_META_RESOURCE : 0;
    add_opened_fork(&fake.volume, fork);
    ml_close(&fake.volume, fork);
    listed = fake.volume.open_forks != NULL;
    fork_record_put(fork);
    afp_fake_server_stop(&fake);
    return listed ? 2 : 0;
}

/*!
 * @brief A server without a Desktop database has no comment pseudo-files
 *
 * The refusal of FPOpenDT is kept: the second stat and the open send nothing.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_server_without_a_desktop_has_no_comments(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    unsigned int opens = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE
                              | VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.file_params = 1;
    fake.refuse = afpOpenDT;
    fake.refusal = kFPCallNotSupported;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (appledouble_getattr(&fake.volume, "/.AppleDouble/file.comment", &st)
            != -ENOENT) {
        ret = 2;
    } else if (appledouble_getattr(&fake.volume, "/.AppleDouble/file.comment",
                                   &st) != -ENOENT) {
        ret = 3;
    } else if (ml_open(&fake.volume, "/.AppleDouble/file.comment", O_RDONLY,
                       &fp) != -ENOENT) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);

    for (unsigned int i = 0; i < fake.ncommands; i++) {
        opens += fake.commands[i] == afpOpenDT;
    }

    return ret ? ret : (opens == 1 ? 0 : 5);
}

/*!
 * @brief A directory's owner change goes by FPSetDirParms, read back
 *
 * Netatalk 2 gets no request: it would give the owner to every file in the
 * directory.
 *
 * @param[in] machine_type  the server's machine type
 * @returns 0, or the number of the step that failed
 */
static int utest_directory_owner_change(const char *machine_type)
{
    struct afp_fake_server fake;
    int netatalk2 = strncmp(machine_type, "Netatalk2", 9) == 0;
    unsigned int dir_sets = 0;
    unsigned int file_sets = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fake.file_params = 1;
    fake.params_dir = 1;
    fake.echo_ids = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, machine_type);
    rc = ml_setattr(&fake.volume, "/dir", ML_SET_UID, 0, 1001, (gid_t) -1, 0);
    afp_fake_server_stop(&fake);

    for (unsigned int i = 0; i < fake.ncommands; i++) {
        dir_sets += fake.commands[i] == afpSetDirParms;
        file_sets += fake.commands[i] == afpSetFileDirParms;
    }

    if (netatalk2) {
        return rc == -EPERM && dir_sets + file_sets == 0 ? 0 : 2;
    }

    if (rc != 0) {
        return 3;
    }

    return dir_sets == 1 && file_sets == 0 && fake.set_bitmap == kFPOwnerIDBit
           && fake.set_uid == 1001 ? 0 : 4;
}

/*!
 * @brief A directory's owner and group change go in one FPSetDirParms
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_directory_owner_and_group_change_in_one_request(void)
{
    struct afp_fake_server fake;
    unsigned int dir_sets = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fake.file_params = 1;
    fake.params_dir = 1;
    fake.echo_ids = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    rc = ml_setattr(&fake.volume, "/dir", ML_SET_UID | ML_SET_GID, 0, 1001,
                    1002, 0);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    for (unsigned int i = 0; i < fake.ncommands; i++) {
        dir_sets += fake.commands[i] == afpSetDirParms;
    }

    return dir_sets == 1 && fake.set_bitmap == (kFPOwnerIDBit | kFPGroupIDBit)
           && fake.set_uid == 1001 && fake.set_gid == 1002 ? 0 : 3;
}

/*!
 * @brief A created mode on another server carries the ids read first
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_created_mode_on_another_server_reads_the_ids(void)
{
    struct afp_fake_server fake;
    unsigned int reads = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Mac mini");
    ml_set_created_mode(&fake.volume, "/file", 0600, 0);
    afp_fake_server_stop(&fake);

    for (unsigned int i = 0; i < fake.ncommands; i++) {
        reads += fake.commands[i] == afpGetFileDirParms;
    }

    return reads == 1 && fake.set_bitmap == kFPUnixPrivsBit
           && fake.set_uid == 1000 && fake.set_gid == 1000 ? 0 : 2;
}

/*!
 * @brief Whether a request's bytes hold a name
 *
 * @param[in] request  the request's first bytes
 * @param[in] size     how many of them
 * @param[in] name     the name
 * @returns 1 when the bytes hold it, 0 otherwise
 */
static int request_holds(const unsigned char *request, size_t size,
                         const char *name)
{
    size_t len = strlen(name);

    for (size_t i = 0; i + len <= size; i++) {
        if (memcmp(request + i, name, len) == 0) {
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief An attribute's request names its file in the volume's form
 *
 * Both spellings of a name are one name on the wire, so both requests
 * carry the decomposed one.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_attribute_name_takes_the_volume_form(void)
{
    struct afp_fake_server fake;
    memset(&fake, 0, sizeof(fake));
    fake.volume.attributes = kSupportsExtAttrs;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    ml_removexattr(&fake.volume, "/caf\xc3\xa9", "user.k");
    ml_removexattr(&fake.volume, "/cafe\xcc\x81", "user.k");
    afp_fake_server_stop(&fake);

    if (fake.ncommands != 2 || fake.commands[0] != afpRemoveExtAttr) {
        return 2;
    }

    if (fake.lengths[0] != fake.lengths[1]) {
        return 3;
    }

    return request_holds(fake.requests[0], sizeof(fake.requests[0]),
                         "cafe\xcc\x81")
           && request_holds(fake.requests[1], sizeof(fake.requests[1]),
                            "cafe\xcc\x81") ? 0 : 4;
}

/*!
 * @brief An attribute's value past the server's quantum fails with E2BIG
 *
 * afpd drops the connection of a command longer than its quantum, so none
 * is sent.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_attribute_past_the_quantum_fails_with_e2big(void)
{
    static const char value[2048];
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.attributes = kSupportsExtAttrs;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = 1024;

    if (ml_setxattr(&fake.volume, "/file", "user.k", value, sizeof(value), 0)
            != -E2BIG) {
        ret = 2;
    } else if (afp_fake_server_count(&fake, afpSetExtAttr) != 0) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Start the fake server, identified as Netatalk
 *
 * @param[in,out] fake  the fake server, zeroed with its fields set
 * @returns afp_fake_server_start()'s result
 */
static int netatalk_start(struct afp_fake_server *fake)
{
    int rc = afp_fake_server_start(fake);

    if (rc == 0) {
        fake->server->server_type = AFPC_SERVER_TYPE_NETATALK;
    }

    return rc;
}

/*!
 * @brief Whether the fake server received only these commands, in their order
 *
 * @param[in] fake   the fake server, stopped
 * @param[in] count  how many commands follow
 * @param[in] ...    the commands
 * @returns 1 when they match, 0 otherwise
 */
static int received_in_order(const struct afp_fake_server *fake,
                             unsigned int count, ...)
{
    va_list commands;
    int match = fake->ncommands == count;
    va_start(commands, count);

    for (unsigned int n = 0; n < count; n++) {
        int command = va_arg(commands, int);
        match = match && fake->commands[n] == command;
    }

    va_end(commands);
    return match;
}

/*!
 * @brief Create and close a file, then stop the fake server
 *
 * @param[in,out] fake   the fake server, started
 * @param[in]     path   UTF-8 path of the file
 * @param[in]     flags  the open's flags
 * @returns create_open_path()'s result, or ml_close()'s after one that opened
 */
static int create_closed(struct afp_fake_server *fake, const char *path,
                         int flags)
{
    struct afp_file_info *fp = NULL;
    int rc = create_open_path(&fake->volume, path, flags, 0640, &fp);

    if (rc == 0) {
        rc = ml_close(&fake->volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(fake);
    return rc;
}

/* A create on a thread of its own, for a case that holds one of its answers */
struct create_call {
    struct afp_volume *volume;
    int result;  /*!< the create's, or the close's after one that opened */
    pthread_t thread;
};

/*!
 * @brief Create /file for reading and writing, and close it
 *
 * @param[in,out] arg  the struct create_call, whose result it sets
 * @returns NULL
 */
static void *create_apart(void *arg)
{
    struct create_call *c = arg;
    struct afp_file_info *fp = NULL;
    c->result = create_open_path(c->volume, "/file", O_RDWR | O_CREAT, 0640,
                                 &fp);

    if (c->result == 0) {
        c->result = ml_close(c->volume, fp);
        fork_record_put(fp);
    }

    return NULL;
}

/*!
 * @brief A create's open goes behind it on Netatalk, its record listed and the
 *        open lock free while both are out, and a mode's read behind the mode
 *
 * @param[in] held  the command held, afpCreateFile or afpSetFileDirParms
 * @returns 0, or the number of the step that failed
 */
static int utest_create_sends_its_open_behind_it(uint8_t held)
{
    struct afp_fake_server fake;
    struct create_call c = { .result = -1 };
    int moded = held == afpSetFileDirParms;
    int listed = 0;
    int locked = -1;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = held;
    fake.volume.extra_flags = moded ? VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX : 0;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    c.volume = &fake.volume;

    if (pthread_create(&c.thread, NULL, create_apart, &c) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else {
        ring_await_out(fake.server, 2);

        /* The creator lets the read hold go just after its second send,
         * which the ring shows first. */
        for (int tries = 0; !moded && tries < 5000 && locked != 0; tries++) {
            locked = pthread_rwlock_trywrlock(&fake.volume.open_lock);

            if (locked != 0) {
                struct timespec ms = { 0, 1000000 };
                nanosleep(&ms, NULL);
            }
        }

        if (locked == 0) {
            const struct afp_file_info *p;
            pthread_mutex_lock(&fake.volume.open_forks_mutex);
            p = fake.volume.open_forks;
            listed = p && !p->largelist_next && p->forkid == 0
                     && p->did == AFP_ROOT_DID
                     && strcmp(p->basename, "file") == 0;
            pthread_mutex_unlock(&fake.volume.open_forks_mutex);
            pthread_rwlock_unlock(&fake.volume.open_lock);
        }

        ret = moded || (locked == 0 && listed) ? 0 : 4;
    }

    afp_fake_server_release(&fake);
    pthread_join(c.thread, NULL);
    afp_fake_server_stop(&fake);

    if (ret == 0 && c.result != 0) {
        ret = 5;
    } else if (ret == 0 && !moded
               && !received_in_order(&fake, 3, afpCreateFile, afpOpenFork,
                                     afpCloseFork)) {
        ret = 6;
    } else if (ret == 0 && moded
               && !received_in_order(&fake, 5, afpCreateFile, afpOpenFork,
                                     afpSetFileDirParms, afpGetFileDirParms,
                                     afpCloseFork)) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A create makes its file whatever flags the kernel gives it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_create_makes_its_file_without_o_creat(void)
{
    struct afp_fake_server fake;
    memset(&fake, 0, sizeof(fake));

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (create_closed(&fake, "/file", O_RDWR) != 0) {
        return 2;
    }

    return received_in_order(&fake, 3, afpCreateFile, afpOpenFork,
                             afpCloseFork) ? 0 : 3;
}

/*!
 * @brief An exclusive create of a name taken closes the fork its open opened
 *
 * @param[in] flags    the open's access mode
 * @param[in] locking  whether the mount denies a second writer
 * @returns 0, or the number of the step that failed
 */
static int utest_exclusive_create_closes_its_opens_fork(int flags,
                                                        int locking)
{
    struct afp_fake_server fake;
    memset(&fake, 0, sizeof(fake));
    fake.name_taken = 1;
    fake.volume.extra_flags = locking ? VOLUME_EXTRA_FLAGS_DENY_WRITE : 0;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (create_closed(&fake, "/file", flags | O_CREAT | O_EXCL) != -EEXIST) {
        return 2;
    }

    if (fake.volume.open_forks != NULL) {
        return 3;
    }

    return received_in_order(&fake, 3, afpCreateFile, afpOpenFork,
                             afpCloseFork) ? 0 : 4;
}

/*!
 * @brief A create waits for its answer before its open
 *
 * @param[in] how  0 for a mount that denies writers, 1 for a thread that does,
 *                 2 for AFP 2, 3 for a server identified as "Mac mini"
 * @returns 0, or the number of the step that failed
 */
static int utest_create_waits_for_its_answer(int how)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.name_taken = 1;
    fake.volume.extra_flags = how == 0 ? VOLUME_EXTRA_FLAGS_DENY_WRITE : 0;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (how == 2) {
        fake.server->using_version = &afp22;
    } else if (how == 3) {
        identify_as(&fake, "Mac mini");
    }

    ll_set_thread_deny_write(how == 1);
    rc = create_closed(&fake, "/file", O_RDWR | O_CREAT | O_EXCL);
    ll_set_thread_deny_write(0);

    if (rc != -EEXIST) {
        return 2;
    }

    return received_in_order(&fake, 1, afpCreateFile) ? 0 : 3;
}

/*!
 * @brief A create whose open finds no file or a folder leaves the name alone
 *
 * @param[in] code        the open's refusal
 * @param[in] err         the errno it gives
 * @param[in] identified  1 for Netatalk, 0 for a server whose open waits
 * @returns 0, or the number of the step that failed
 */
static int utest_another_clients_object_stays(int32_t code, int err,
                                              int identified)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.refusals[0].command = afpOpenFork;
    fake.refusals[0].code = code;

    if ((identified ? netatalk_start(&fake) : afp_fake_server_start(&fake))
            != 0) {
        return 1;
    }

    rc = create_closed(&fake, "/file", O_RDWR | O_CREAT);

    if (rc != -err) {
        return 2;
    }

    return received_in_order(&fake, 2, afpCreateFile, afpOpenFork) ? 0 : 3;
}

/*!
 * @brief A refused open deletes the created file, but a deny conflict keeps it
 *
 * @param[in] code  the open's refusal
 * @param[in] err   the errno it gives
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_open_after_its_create(int32_t code, int err)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;
    fake.params_cnid = 50;
    fake.refusals[0].command = afpOpenFork;
    fake.refusals[0].code = code;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    rc = create_closed(&fake, "/file", O_RDWR | O_CREAT);

    if (rc != -err) {
        return 2;
    }

    if (code == kFPDenyConflict) {
        return received_in_order(&fake, 4, afpCreateFile, afpOpenFork,
                                 afpSetFileDirParms, afpGetFileDirParms)
               && fake.set_uid == UINT32_MAX ? 0 : 3;
    }

    return received_in_order(&fake, 3, afpCreateFile, afpOpenFork,
                             afpDelete) ? 0 : 4;
}

/*!
 * @brief A failed create closes its open's fork and fails as the create says
 *
 * @param[in] open_refused  whether the open finds no file
 * @returns 0, or the number of the step that failed
 */
static int utest_failed_create_fails_its_open(int open_refused)
{
    struct afp_fake_server fake;
    memset(&fake, 0, sizeof(fake));
    fake.refusals[0].command = afpCreateFile;
    fake.refusals[0].code = kFPAccessDenied;
    fake.refusals[1].command = open_refused ? afpOpenFork : 0;
    fake.refusals[1].code = kFPObjectNotFound;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (create_closed(&fake, "/file", O_RDWR | O_CREAT) != -EACCES) {
        return 2;
    }

    if (open_refused) {
        return received_in_order(&fake, 2, afpCreateFile, afpOpenFork)
               ? 0 : 3;
    }

    return received_in_order(&fake, 3, afpCreateFile, afpOpenFork,
                             afpCloseFork)
           && fake.volume.open_forks == NULL ? 0 : 4;
}

/*!
 * @brief A create that finds a file, and afpsld's O_CREAT open, set no mode
 *
 * @param[in] found  1 for a name taken, 0 for afpsld's open of a new file
 * @returns 0, or the number of the step that failed
 */
static int utest_create_without_a_mode_to_set(int found)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;
    fake.name_taken = (uint8_t) found;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (found) {
        rc = create_closed(&fake, "/file", O_RDWR | O_CREAT);
    } else {
        rc = ml_open(&fake.volume, "/file", O_RDWR | O_CREAT, &fp);

        if (rc == 0) {
            rc = ml_close(&fake.volume, fp);
            fork_record_put(fp);
        }

        afp_fake_server_stop(&fake);
    }

    if (rc != 0) {
        return 2;
    }

    return received_in_order(&fake, 3, afpCreateFile, afpOpenFork,
                             afpCloseFork) ? 0 : 3;
}

/*!
 * @brief afpsld's O_CREAT open of a resource fork goes behind the file's create
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_afpsld_resource_fork_create_sends_its_open_behind(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fake.refusals[0].command = afpCreateFile;
    fake.refusals[0].code = kFPAccessDenied;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/.AppleDouble/file", O_RDWR | O_CREAT, &fp);
    afp_fake_server_stop(&fake);

    if (rc != -EACCES) {
        return 2;
    }

    return received_in_order(&fake, 3, afpCreateFile, afpOpenFork,
                             afpCloseFork) ? 0 : 3;
}

/*!
 * @brief afpsld's exclusive open of a name taken waits for its create's answer
 *
 * afpsld's open follows no lookup of the name.
 *
 * @param[in] path  the data fork's path, or the resource fork's
 * @returns 0, or the number of the step that failed
 */
static int utest_afpsld_exclusive_create_waits_for_its_create(
    const char *path)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fake.name_taken = 1;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, path, O_RDWR | O_CREAT | O_EXCL, &fp);
    afp_fake_server_stop(&fake);

    if (rc != -EEXIST) {
        return 2;
    }

    return received_in_order(&fake, 1, afpCreateFile) ? 0 : 3;
}

/*!
 * @brief The read behind a created mode answers the stat after the create
 *
 * @param[in] mode        the mode the server's read gives, 0 for 0644
 * @param[in] refuse_set  whether the server refuses the mode
 * @returns 0, or the number of the step that failed
 */
static int utest_created_mode_is_read_into_the_record(uint32_t mode,
                                                      int refuse_set)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    unsigned int reads;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;
    fake.params_cnid = 50;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fake.params_mode = mode;
    fake.refuse_privs = (uint8_t) refuse_set;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (create_open_path(&fake.volume, "/file", O_RDWR | O_CREAT, 0640, &fp)
            != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    reads = afp_fake_server_count(&fake, afpGetFileDirParms);

    if (getattr_path(&fake.volume, "/file", &st) != 0) {
        ret = 3;
    } else if (afp_fake_server_count(&fake, afpGetFileDirParms) != reads) {
        ret = 4;
    } else if (st.st_mode != (mode ? mode : 0100644U)) {
        ret = 5;
    }

    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && !received_in_order(&fake, 5, afpCreateFile, afpOpenFork,
                                       afpSetFileDirParms, afpGetFileDirParms,
                                       afpCloseFork)) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A created mode's read that fails or has no node ID leaves no record
 *
 * @param[in] no_id  1 for a read without a node ID, 0 for a refused read
 * @returns 0, or the number of the step that failed
 */
static int utest_unread_created_mode_leaves_no_record(int no_id)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    unsigned int reads;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;
    fake.params_cnid = 50;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fake.params_no_id = no_id ? 1 : 0;
    fake.refusals[0].command = no_id ? 0 : afpGetFileDirParms;
    fake.refusals[0].code = kFPAccessDenied;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (create_open_path(&fake.volume, "/file", O_RDWR | O_CREAT, 0640, &fp)
            != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    reads = afp_fake_server_count(&fake, afpGetFileDirParms);

    if (getattr_path(&fake.volume, "/file", &st) != 0) {
        ret = 3;
    } else if (afp_fake_server_count(&fake, afpGetFileDirParms)
               != reads + 1) {
        ret = 4;
    }

    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A create on another server reads the ids before its mode's set
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_created_mode_elsewhere_reads_the_ids_first(void)
{
    struct afp_fake_server fake;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Mac mini");

    if (create_closed(&fake, "/file", O_RDWR | O_CREAT) != 0) {
        return 2;
    }

    return received_in_order(&fake, 5, afpCreateFile, afpOpenFork,
                             afpGetFileDirParms, afpSetFileDirParms,
                             afpCloseFork) && fake.set_uid == 1000 ? 0 : 3;
}

/*!
 * @brief A created mode forgets the folder's record, as afpd dates the folder
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_created_mode_forgets_the_folders_record(void)
{
    struct afp_fake_server fake;
    struct stat st;
    unsigned char made = 0;
    unsigned int reads = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;
    fake.params_cnid = 50;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fake.cnid_by_name = 1;
    /* Every read is the folder's. */
    fake.params_dirs = 0x7;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (getattr_path(&fake.volume, "/d", &st) != 0 || !S_ISDIR(st.st_mode)
            || ml_creat(&fake.volume, "/d/file", 0640, &made) != 0 || !made
            || getattr_path(&fake.volume, "/d", &st) != 0) {
        ret = 2;
    } else if ((reads = afp_fake_server_count(&fake, afpGetFileDirParms)) == 0
               || getattr_path(&fake.volume, "/d", &st) != 0
               || afp_fake_server_count(&fake, afpGetFileDirParms) != reads) {
        /* The folder's record answers a stat until the mode's set. */
        ret = 3;
    } else {
        ml_set_created_mode(&fake.volume, "/d/file", 0640, 0);

        if (getattr_path(&fake.volume, "/d", &st) != 0) {
            ret = 4;
        } else if (afp_fake_server_count(&fake, afpGetFileDirParms)
                   != reads + 1) {
            ret = 5;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A create that finds a file truncates it, and a refused open keeps it
 *
 * @param[in] refused  whether the server refuses the open
 * @returns 0, or the number of the step that failed
 */
static int utest_found_file_on_netatalk(int refused)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.name_taken = 1;
    fake.refusals[0].command = refused ? afpOpenFork : 0;
    fake.refusals[0].code = kFPAccessDenied;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    rc = create_closed(&fake, "/file", O_RDWR | O_CREAT | O_TRUNC);

    if (rc != (refused ? -EACCES : 0)) {
        return 2;
    }

    if (refused) {
        return received_in_order(&fake, 2, afpCreateFile, afpOpenFork)
               ? 0 : 3;
    }

    return received_in_order(&fake, 4, afpCreateFile, afpOpenFork,
                             afpSetForkParms, afpCloseFork) ? 0 : 4;
}

/*!
 * @brief A create on a read-only volume fails with EROFS and sends nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_only_create_open_fails_with_erofs(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.attributes = kReadOnly;
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (netatalk_start(&fake) != 0) {
        return 1;
    }

    if (create_open_path(&fake.volume, "/file", O_RDONLY | O_CREAT, 0640, &fp)
            != -EROFS) {
        ret = 2;
    }

    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    return fake.ncommands == 0 ? 0 : 4;
}

/*!
 * @brief Start a fake server whose file 55 answers as a name in folder 30
 *
 * @param[in,out] fake  the fake server, zeroed but for the case's own knobs
 * @param[in]     name  the name the file's answers carry
 * @returns 0, or -1 when the server cannot start
 */
static int node_start(struct afp_fake_server *fake, const char *name)
{
    fake->file_params = 1;
    fake->params_cnid = 55;
    fake->params_parent = 30;
    fake->params_name = name;

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    /* As afpd's volumes: a request names an object in UTF-8. */
    fake->volume.attributes |= kSupportsUTF8Names;
    fake->volume.mapping = AFP_MAPPING_COMMON;
    walk_now = 1000;
    fake->volume.cache.clock = walk_clock;
    fake->volume.cache.wall = walk_clock;
    return 0;
}

/*!
 * @brief A record of an object for the cache, its parameters holding a minute
 *
 * @param[in] cnid   its node ID
 * @param[in] isdir  1 for a folder
 * @returns the record
 */
static struct afp_dirent node_record(unsigned int cnid, int isdir)
{
    struct afp_dirent e;
    memset(&e, 0, sizeof(e));
    e.cnid = cnid;
    e.isdir = (uint8_t) isdir;
    e.mod_ns = afp_ns_from_sec(walk_now - 1000);
    e.valid = kFPNodeIDBit | kFPModDateBit;
    return e;
}

/*!
 * @brief Refuse a fake server's nth request of a command, from 0
 *
 * @param[in,out] fake     the fake server, not started
 * @param[in]     i        the refusal's entry
 * @param[in]     command  the AFP command
 * @param[in]     nth      its request refused
 * @param[in]     code     the refusal's AFP result
 */
static void refuse_nth(struct afp_fake_server *fake, unsigned int i,
                       uint8_t command, uint8_t nth, int32_t code)
{
    fake->refusals[i].command = command;
    fake->refusals[i].nth = nth;
    fake->refusals[i].code = code;
}

/*!
 * @brief A getattr by inode without a record sends one FPGetFileDirParms of
 *        its number and stores its record at the reply's parent and name
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_node_without_a_record_is_found_by_its_number(void)
{
    struct afp_fake_server fake;
    struct stat st;
    uint32_t did;
    unsigned int stored;
    int rc;
    memset(&fake, 0, sizeof(fake));

    if (node_start(&fake, "lone") != 0) {
        return 1;
    }

    rc = ml_getattr_node(&fake.volume, 55, 0, NULL, &st);
    stored = dir_cache_node_id(&fake.volume, 30, "lone");
    afp_fake_server_stop(&fake);
    memcpy(&did, fake.requests[0] + 4, sizeof(did));

    if (rc != 0 || st.st_ino != 55) {
        return 2;
    }

    if (!received_in_order(&fake, 1, afpGetFileDirParms) || ntohl(did) != 55) {
        return 3;
    }

    return stored == 55 ? 0 : 4;
}

/*!
 * @brief A getattr by inode whose cached name another object holds takes the
 *        fallback once and answers from it, or ESTALE where it finds nothing
 *
 * @param[in] gone  1 for a fallback that finds no object, on a volume
 *                  without file IDs
 * @returns 0, or the number of the step that failed
 */
static int utest_node_at_another_object_takes_the_fallback(int gone)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    struct stat st;
    unsigned int stored;
    int rc;
    memset(&fake, 0, sizeof(fake));
    /* The cached name's answer carries another node ID. */
    fake.params_moved = 1;

    if (gone) {
        refuse_nth(&fake, 0, afpGetFileDirParms, 1, kFPObjectNotFound);
    }

    if (node_start(&fake, "new") != 0) {
        return 1;
    }

    e = node_record(55, 0);
    dir_cache_upsert(&fake.volume, 30, "old", &e,
                     dir_cache_changes(&fake.volume));
    /* Its parameters lapse; its identity holds. */
    walk_now += DIR_CACHE_STAT_TTL_MAX + 1;
    rc = ml_getattr_node(&fake.volume, 55, 0, NULL, &st);
    stored = dir_cache_node_id(&fake.volume, 30, "new");
    afp_fake_server_stop(&fake);

    if (!received_in_order(&fake, 2, afpGetFileDirParms, afpGetFileDirParms)) {
        return 2;
    }

    if (gone) {
        return rc == -ESTALE ? 0 : 3;
    }

    return rc == 0 && st.st_ino == 55 && stored == 55 ? 0 : 4;
}

/*!
 * @brief A number refused as a directory ID or answered no object is resolved
 *        by FPResolveID; a file gone answers ESTALE
 *
 * @param[in] refusal  the FPGetFileDirParms answer: kFPObjectTypeErr, as
 *                     Netatalk 3.1 answers, or kFPObjectNotFound
 * @param[in] gone     1 for FPResolveID's kFPIDNotFound
 * @returns 0, or the number of the step that failed
 */
static int utest_number_resolved_by_file_id(int32_t refusal, int gone)
{
    struct afp_fake_server fake;
    struct stat st;
    int rc;
    memset(&fake, 0, sizeof(fake));
    refuse_nth(&fake, 0, afpGetFileDirParms, 0, refusal);

    if (gone) {
        refuse_nth(&fake, 1, afpResolveID, 0, kFPIDNotFound);
    }

    if (node_start(&fake, "f") != 0) {
        return 1;
    }

    fake.volume.attributes |= kSupportsFileIDs;
    rc = ml_getattr_node(&fake.volume, 55, 0, NULL, &st);
    afp_fake_server_stop(&fake);

    if (!received_in_order(&fake, 2, afpGetFileDirParms, afpResolveID)) {
        return 2;
    }

    if (gone) {
        return rc == -ESTALE ? 0 : 3;
    }

    return rc == 0 && st.st_ino == 55 ? 0 : 4;
}

/*!
 * @brief An open file's getattr sends FPGetForkParms without a record, nothing
 *        at a live one; its kFPObjectNotFound takes the fallback by the number
 *
 * @param[in] gone  1 for FPGetForkParms answered kFPObjectNotFound
 * @returns 0, or the number of the step that failed
 */
static int utest_open_file_getattr_goes_by_its_fork(int gone)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_dirent e;
    struct stat st;
    struct stat cached;
    unsigned int before;
    unsigned int after = 0;
    uint32_t did = 0;
    int cached_rc = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));

    if (gone) {
        refuse_nth(&fake, 0, afpGetForkParms, 0, kFPObjectNotFound);
    }

    if (node_start(&fake, "f") != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    dir_cache_remove(&fake.volume, AFP_ROOT_DID, "f");
    before = fake.ncommands;
    rc = ml_getattr_node(&fake.volume, 55, 0, NULL, &st);

    if (!gone) {
        e = node_record(55, 0);
        dir_cache_upsert(&fake.volume, AFP_ROOT_DID, "f", &e,
                         dir_cache_changes(&fake.volume));
        after = fake.ncommands;
        cached_rc = ml_getattr_node(&fake.volume, 55, 0, NULL, &cached);
    }

    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (rc != 0 || st.st_ino != 55 || fake.commands[before] != afpGetForkParms) {
        return 3;
    }

    if (gone) {
        memcpy(&did, fake.requests[before + 1] + 4, sizeof(did));
        return fake.commands[before + 1] == afpGetFileDirParms
               && ntohl(did) == 55 ? 0 : 4;
    }

    return after == before + 1 && cached_rc == 0 && cached.st_ino == 55
           && fake.commands[after] == afpCloseFork ? 0 : 5;
}

/*!
 * @brief A getattr by a fork of an ended session goes as for no fork, by the
 *        number, on the worker and through the front end's ask
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_getattr_of_an_ended_sessions_fork_goes_as_no_fork(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct ml_ask a;
    struct stat st;
    struct stat asked_st;
    unsigned int session;
    unsigned int before;
    int asked;
    int rc;
    memset(&fake, 0, sizeof(fake));
    memset(&a, 0, sizeof(a));
    memset(&asked_st, 0, sizeof(asked_st));

    if (node_start(&fake, "f") != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    dir_cache_remove(&fake.volume, AFP_ROOT_DID, "f");
    session = __atomic_load_n(&fp->session, __ATOMIC_RELAXED);
    __atomic_store_n(&fp->session,
                     afp_server_session_generation(fake.server) + 1,
                     __ATOMIC_RELAXED);
    before = fake.ncommands;
    rc = ml_getattr_node(&fake.volume, 55, 0, fp, &st);
    /* The front end's ask, its fork's request refused the same way, goes on
     * the worker. */
    dir_cache_remove(&fake.volume, AFP_ROOT_DID, "f");
    asked = ml_getattr_ask(&fake.volume, 55, 0, fp, &a, NULL, NULL);
    asked = asked < 0 ? asked : ml_getattr_answer(&a, &asked_st);
    /* The close goes in the fork's own session. */
    __atomic_store_n(&fp->session, session, __ATOMIC_RELAXED);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (rc != 0 || st.st_ino != 55) {
        return 3;
    }

    if (fake.ncommands <= before
            || fake.commands[before] != afpGetFileDirParms) {
        return 4;
    }

    return asked == 0 && asked_st.st_ino == 55 ? 0 : 5;
}

/*!
 * @brief An open by inode whose live record's address holds a folder takes
 *        the fallback once and opens the file where it went
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_node_open_at_a_folder_takes_the_fallback(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_dirent e;
    int rc;
    memset(&fake, 0, sizeof(fake));
    refuse_nth(&fake, 0, afpOpenFork, 0, kFPObjectTypeErr);

    if (node_start(&fake, "went") != 0) {
        return 1;
    }

    e = node_record(55, 0);
    dir_cache_upsert(&fake.volume, 30, "x", &e,
                     dir_cache_changes(&fake.volume));
    rc = ml_open_node(&fake.volume, 55, 0, O_RDONLY, &fp);

    if (rc == 0) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return received_in_order(&fake, 4, afpOpenFork, afpGetFileDirParms,
                             afpOpenFork, afpCloseFork) ? 0 : 3;
}

/*!
 * @brief A truncation or a readlink by inode, whose open compares the reply's
 *        node ID, opens at a lapsed record's address with no fallback first
 *
 * @param[in] link  1 for the readlink, 0 for the truncation
 * @returns 0, or the number of the step that failed
 */
static int utest_compared_node_request_takes_a_lapsed_address(int link)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    char target[64];
    int rc;
    memset(&fake, 0, sizeof(fake));

    if (node_start(&fake, "f") != 0) {
        return 1;
    }

    e = node_record(55, 0);
    dir_cache_upsert(&fake.volume, 30, "f", &e,
                     dir_cache_changes(&fake.volume));
    walk_now += DIR_CACHE_DID_TTL + 1;
    rc = link ? ml_readlink_node(&fake.volume, 55, target, sizeof(target))
         : ml_truncate_node(&fake.volume, 55, 0, 0);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return fake.ncommands > 0 && fake.commands[0] == afpOpenFork ? 0 : 3;
}

/*!
 * @brief A replace's walk asks the server for a folder the cache holds no
 *        record of, and meets the source above it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_replace_walk_asks_a_folder_without_a_record(void)
{
    struct afp_fake_server fake;
    struct ml_target from = { AFP_ROOT_DID, "src", "src" };
    struct ml_target to = { 41, "dst", "dst" };
    struct ml_tail tail;
    struct afp_dirent e;
    uint32_t did;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_dir = 1;
    fake.params_cnid = 42;
    fake.params_parent = 40;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    walk_now = 1000;
    fake.volume.cache.clock = walk_clock;
    fake.volume.cache.wall = walk_clock;
    e = node_record(40, 1);
    dir_cache_upsert(&fake.volume, AFP_ROOT_DID, "src", &e,
                     dir_cache_changes(&fake.volume));
    rc = ml_rename_flags_at(&fake.volume, &from, &to, ML_RENAME_REPLACE,
                            &tail);
    ml_tail_run(&tail);
    afp_fake_server_stop(&fake);
    memcpy(&did, fake.requests[2] + 4, sizeof(did));

    if (rc != -EINVAL) {
        return 2;
    }

    return received_in_order(&fake, 3, afpGetFileDirParms, afpGetFileDirParms,
                             afpGetFileDirParms) && ntohl(did) == 41 ? 0 : 3;
}

/*!
 * @brief Check the requests each operation sends and what it returns
 *
 * @param[in] argc  argument count
 * @param[in] argv  --tap for TAP output
 * @returns EXIT_SUCCESS, or EXIT_FAILURE at the first failed check
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_exclusive_open_of_a_name_taken_fails(), 0,
             "an exclusive open of a name taken fails at its soft create");
    TEST_int(utest_open_that_finds_the_file_empties_it(), 0,
             "an O_TRUNC open that finds the file it would create empties it");
    TEST_int(utest_open_without_write_access_creates(), 0,
             "an open without write access creates the file it names");
    TEST_int(utest_read_only_create_fails_with_erofs(), 0,
             "a create the server refuses as read-only fails with EROFS");
    TEST_int(utest_refused_open_removes_its_file(), 0,
             "an open the server refuses removes the file its create made");
    TEST_int(utest_refused_truncation_closes_its_fork(), 0,
             "a truncation by path the server refuses closes its fork");
    TEST_int(utest_refused_lookup_stops_each_operation(), 0,
             "a refused lookup stops each operation with EACCES");
    TEST_int(utest_read_only_refusals_give_erofs(), 0,
             "an open, a mkdir, a delete and a length change refused as "
             "read-only give EROFS");
    TEST_int(utest_read_only_volume_refuses_changes(), 0,
             "a volume the client knows is read-only refuses changes with "
             "EROFS");
    TEST_int(utest_length_change_on_a_suspended_session_fails(), 0,
             "a length change on a suspended session fails without a "
             "request");
    TEST_int(utest_time_set_sends_one_request(), 0,
             "a time set sends one request, and fails on a suspended session");
    TEST_int(utest_read_only_time_set_gives_erofs(), 0,
             "a time set refused with kFPVolLocked fails with EROFS");
    TEST_int(utest_owner_change_without_common_mapping_sends_nothing(), 0,
             "without the common mapping a change of owner takes no "
             "request");
    TEST_int(utest_refused_mode_sends_the_time_alone(1), 0,
             "a mode refused with a time asked gives the time's own refusal");
    TEST_int(utest_refused_mode_sends_the_time_alone(0), 0,
             "a mode refused with a time asked sets the time, then EPERM");
    TEST_int(utest_comment_write_sends_the_bytes_written(), 0,
             "a comment's write sends the bytes written");
    TEST_int(utest_comment_write_at_an_offset_keeps_the_start(), 0,
             "a comment's write at an offset keeps the bytes before it");
    TEST_int(utest_comment_truncation_sends_the_start(), 0,
             "a comment's truncation sends the comment's first bytes");
    TEST_int(utest_comment_write_stops_at_its_limit(), 0,
             "a comment's write stops at the 199 bytes AFP stores");
    TEST_int(utest_comment_truncation_to_the_read_length_is_sent(), 0,
             "a comment's truncation goes to the server at the read's length");
    TEST_int(utest_comment_write_keeps_to_its_limit(), 0,
             "a comment's write sends no more than AFP stores");
    TEST_int(utest_afp2_read_past_the_bound_asks_the_length(0), 0,
             "an AFP 2 read past 2 GiB asks the fork's length");
    TEST_int(utest_afp2_read_past_the_bound_asks_the_length(1), 0,
             "an AFP 2 read past 2 GiB of a resource fork asks its length");
    TEST_int(utest_afp2_read_past_a_saturated_length_overflows(), 0,
             "an AFP 2 read past a fork of 4 GiB fails with EOVERFLOW");
    TEST_int(utest_afp2_open_of_a_directory_fails_with_eisdir(), 0,
             "an AFP 2 open of a directory fails with EISDIR");
    TEST_int(utest_afp2_root_is_the_volume_in_directory_1(), 0,
             "an AFP 2 lookup of the volume's root alone names the volume "
             "in directory 1");
    TEST_int(utest_name_length_counts_in_the_volume_encoding(), 0,
             "a name's length counts in the volume's encoding");
    TEST_int(utest_locked_file_refusals_give_eperm(), 0,
             "a locked file's delete and write open fail with EPERM");
    TEST_int(utest_unset_mode_sends_the_time_alone(), 0,
             "a mode the server does not set sends the time asked alone");
    TEST_int(utest_negative_length_fails_with_einval(), 0,
             "a negative length fails with EINVAL without a request");
    TEST_int(utest_comment_of_a_file_without_one_is_empty(), 0,
             "a file without a comment shows an empty one, which reads as "
             "empty");
    TEST_int(utest_mode_requests_carry_unset_ids(1), 0,
             "a created file's mode request carries ids of -1 on Netatalk");
    TEST_int(utest_mode_requests_carry_unset_ids(0), 0,
             "a file's mode change carries ids of -1 on Netatalk");
    TEST_int(utest_set_id_file_keeps_its_owner(), 0,
             "a set-ID file keeps its owner without a request");
    TEST_int(utest_netatalk2_directory_special_bit_is_read_back(), 0,
             "Netatalk 2 reads back a directory's special bit it kept");
    TEST_int(utest_misplaced_time_is_not_carried(1), 0,
             "a mode change carries no unset time");
    TEST_int(utest_misplaced_time_is_not_carried(2), 0,
             "a mode change carries no time before 1970");
    TEST_int(utest_misplaced_time_is_not_carried(3), 0,
             "a symlink's mode change carries no time");
    TEST_int(utest_pseudo_file_create_sends_nothing(), 0,
             "a pseudo-file's create sends nothing");
    TEST_int(utest_server_icon_opens_read_only(), 0,
             "the server icon opens for reading alone");
    TEST_int(utest_comment_reads_at_an_offset(), 0,
             "a comment reads from the offset asked, as often as asked");
    TEST_int(utest_comment_read_of_a_gone_file_fails(), 0,
             "a comment's read of a file that is gone fails with ENOENT");
    TEST_int(utest_owner_change_carries_the_group_as_unset(0), 0,
             "a file's owner change on Netatalk carries the group as -1");
    TEST_int(utest_owner_change_carries_the_group_as_unset(1), 0,
             "a file's owner change reads back the owner alone");
    TEST_int(utest_delete_measures_the_name_first(), 0,
             "a delete measures the name before it looks anything up");
    TEST_int(utest_directory_finder_info_is_a_regular_file(), 0,
             "a directory's Finder information is a regular file, and it "
             "has no resource fork");
    TEST_int(utest_comment_path_changes_reach_the_server(0), 0,
             "a comment's truncation by path sets its length");
    TEST_int(utest_comment_path_changes_reach_the_server(1), 0,
             "a comment's O_TRUNC open empties it");
    TEST_int(utest_refused_lookup_fails_the_pseudo_files(), 0,
             "a refused lookup fails the file's pseudo-files");
    TEST_int(utest_pseudo_file_name_takes_the_volume_encoding(), 0,
             "a pseudo-file's name takes the volume's encoding");
    TEST_int(utest_read_only_finder_info_change_gives_erofs(), 0,
             "a read-only filesystem's refusal of Finder information is EROFS");
    TEST_int(utest_symlink_finder_info_sends_no_time(), 0,
             "Finder information that makes a file a symlink sends no time");
    TEST_int(utest_lapsed_directories_are_looked_up_together(), 0,
             "directories whose records have lapsed are looked up together");
    TEST_int(utest_trailing_slash_names_the_last_folder(), 0,
             "a path that ends in a slash names its last folder, its "
             "folders' records lapsed");
    TEST_int(utest_fresh_walk_looks_folders_up_together(), 0,
             "a walk that reads every component from the server looks its "
             "folders up together");
    TEST_int(utest_cached_directory_is_not_asked_again(), 0,
             "a directory the cache still answers for is not asked again");
    TEST_int(utest_moved_directory_ends_the_lookups_together(), 0,
             "an answer that names another ID ends the lookups sent with it");
    TEST_int(utest_later_not_found_is_stored(0), 0,
             "a later lookup's \"not found\" is stored as an absence");
    TEST_int(utest_later_not_found_is_stored(1), 0,
             "a \"not found\" behind a folder dated later is stored as an "
             "absence");
    TEST_int(utest_unanswered_lookups_fail_at_the_expiry(), 0,
             "lookups the server leaves unanswered fail the walk at the "
             "connection's expiry");
    TEST_int(utest_dropped_walk_tries_one_reconnect(), 0,
             "a walk on a dropped connection tries one reconnect, not one "
             "per lookup");
    TEST_int(utest_refused_name_ends_the_lookups_before_it(), 0,
             "a name the volume refuses is asked after the directory before");
    TEST_int(utest_eight_lookups_go_together(), 0,
             "no more than eight lookups go together");
    TEST_int(utest_file_on_the_path_ends_the_lookups(), 0,
             "a file on the path ends the lookups sent with it");
    TEST_int(utest_overtaken_lookup_is_not_stored(0), 0,
             "a lookup's answer that a removal overtook is not stored");
    TEST_int(utest_folders_dated_later_keep_the_answers_behind_them(), 0,
             "a walk through folders dated later stores the answers behind "
             "them");
    TEST_int(utest_overtaken_lookup_is_not_stored(1), 0,
             "a removal keeps out the answer behind a folder dated later");
    TEST_int(utest_answer_without_a_node_id_fails_the_walk(), 0,
             "a lookup answered without a node ID fails the walk");
    TEST_int(utest_walk_waits_for_every_lookup_it_sent(), 0,
             "a walk waits for every lookup it sent, those after a refused "
             "one included");
    TEST_int(utest_lookup_waits_for_a_place(), 0,
             "a lookup the ring has no place for waits for one");
    TEST_int(utest_walk_waits_for_a_place(), 0,
             "a walk that finds no place for a lookup waits for one");
    TEST_int(utest_first_lookup_waits_for_its_threads_place(), 0,
             "a walk's first lookup waits for a place its own thread's "
             "requests hold");
    TEST_int(utest_pages_ahead_ask_for_afpds_largest_entries(), 0,
             "a page asked for ahead takes as many of afpd's largest entries "
             "as the first reply holds");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .counted = 5000, .held = 2, .out = AFP_LISTING_PAGES,
        .requests = 20
    }), 0, "a large listing asks for sixteen pages ahead from its second on");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .asked = 5000, .held = 1, .out = 2, .params = 1,
        .requests = 20
    }), 0, "a count the caller does not hold is asked for beside the first "
    "page");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 4925, .counted = 4925, .requests = 19
    }), 0, "a directory that ends at a page's end asks for one page past it, "
    "which ends the listing");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2271, .counted = 2271, .requests = 3
    }), 0, "a directory a page longer than its first asks for that page and "
    "the one past the end together");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 300, .counted = 2000, .stride = 22, .requests = 17
    }), 0, "a count past the end of a directory its first page holds asks "
    "for a window of pages at that page's stride, which end the listing");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 1, .counted = 300, .stride = 1, .requests = 17
    }), 0, "a first page shorter than one of afpd's largest entries asks for "
    "pages ahead of one entry");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 300, .page = 267, .counted = 300, .stride = 19,
        .requests = 4
    }), 0, "a first reply of 8,032 bytes asks for pages ahead of 19 entries, "
    "afpd's largest taking 402 bytes");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 100, .page = 40, .counted = 100, .stride = 2, .requests = 32
    }), 0, "a first reply of 1,222 bytes asks for pages ahead of 2 entries, "
    "its 22 bytes of headers not among the entries'");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .counted = 3000, .requests = 10
    }), 0, "a count the directory has outgrown ends the pages ahead, and the "
    "listing goes on a page at a time");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .over = 30, .counted = 5000, .requests = 20
    }), 0, "a page of more entries than asked for ends the pages ahead");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .unlisted = 10, .counted = 5400, .requests = 24
    }), 0, "a listing's end repeats no entry the server counts past");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .params = 1, .requests = 4
    }), 0, "a server that gives no count lists a page at a time");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .counted = 5000, .room = 2, .held = 2, .out = 2,
        .requests = 20
    }), 0, "a listing at a replay cache of two waits for its places");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .counted = 5000, .room = 1, .held = 2, .out = 1,
        .requests = 20
    }), 0, "a replay cache with one place takes the pages ahead in turn");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .asked = 5000, .room = 1, .held = 1, .out = 1,
        .params = 1, .requests = 20
    }), 0, "a count waits for its place in a replay cache of one");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .asked = 5000, .room = 1, .own = 1, .params = 1,
        .requests = 20
    }), 0, "a first page waits for its place behind the caller's own "
    "request");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .counted = 5000, .root = 1, .requests = 4
    }), 0, "a volume's root lists a page at a time");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .asked = 5000, .root = 1, .requests = 4
    }), 0, "a volume's root asks for no count");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .counted = 5000, .afp30 = 1, .requests = 21
    }), 0, "a session of AFP 3.0 lists a page at a time");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 5000, .asked = 5000, .afp30 = 1, .requests = 21
    }), 0, "a session of AFP 3.0 asks for no count");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 150, .page = 41, .fat = 60, .counted = 150, .requests = 27
    }), 0, "a page cut short ends the pages ahead, and the listing goes on a "
    "page at a time from its end");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 100, .page = 41, .fat = 95, .counted = 100, .requests = 28
    }), 0, "a cut page with a later page past the end starts the listing "
    "again");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 100, .page = 41, .fat = 95, .twin = 98, .counted = 100,
        .requests = 28
    }), 0, "a second name of one object is listed after a cut page");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 100, .page = 41, .fat = 95, .same = 98, .counted = 100,
        .requests = 28
    }), 0, "a second object under one name is listed after a cut page");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 100, .page = 41, .fat = 95, .gone = 30, .counted = 100,
        .requests = 27
    }), 0, "a listing whose place the server lost starts again");
    TEST_int(utest_listing_asks_for_a_count_the_cache_lost(), 0,
             "a listing after the client's change in its directory asks for "
             "the count again");
    TEST_int(utest_overtaken_page_is_not_stored(), 0,
             "a page asked for ahead that a removal overtook stores no entry");
    TEST_int(utest_failed_listing_gives_up_its_pages(), 0,
             "a listing that fails with pages still out gives them up");
    TEST_int(utest_refused_first_page_waits_for_its_count(), 0,
             "a refused first page waits for the count asked behind it");
    TEST_int(utest_open_answered_param_error_fails_with_eio(), 0,
             "an open the server answers with kFPParamErr fails with EIO");
    TEST_int(utest_forkless_close_unlists_it(0), 0,
             "a data fork's record without a fork leaves the list at its close");
    TEST_int(utest_forkless_close_unlists_it(1), 0,
             "a resource fork's record without a fork leaves the list at its "
             "close");
    TEST_int(utest_server_without_a_desktop_has_no_comments(), 0,
             "a server without a Desktop database has no comment pseudo-files");
    TEST_int(utest_directory_owner_change("Netatalk4.2.3"), 0,
             "a directory's owner change on Netatalk 3 and later goes by "
             "FPSetDirParms");
    TEST_int(utest_directory_owner_change("Mac mini"), 0,
             "a directory's owner change on another server goes by "
             "FPSetDirParms");
    TEST_int(utest_directory_owner_change("Netatalk2.2.6"), 0,
             "a directory's owner change on Netatalk 2 is EPERM without a "
             "request");
    TEST_int(utest_created_mode_on_another_server_reads_the_ids(), 0,
             "a created mode on another server carries the ids read first");
    TEST_int(utest_directory_owner_and_group_change_in_one_request(), 0,
             "a directory's owner and group change go in one FPSetDirParms");
    TEST_int(utest_attribute_name_takes_the_volume_form(), 0,
             "an attribute's request names its file in the volume's form");
    TEST_int(utest_attribute_past_the_quantum_fails_with_e2big(), 0,
             "an attribute's value past the server's quantum fails with "
             "E2BIG, unsent");
    TEST_int(utest_create_sends_its_open_behind_it(afpCreateFile), 0,
             "a create's open goes behind it on Netatalk, its record listed "
             "before both and the open lock free while they are out");
    TEST_int(utest_create_sends_its_open_behind_it(afpSetFileDirParms), 0,
             "a created file's mode goes with a read behind it on Netatalk");
    TEST_int(utest_create_makes_its_file_without_o_creat(), 0,
             "a create makes its file without O_CREAT in its flags");
    TEST_int(utest_exclusive_create_closes_its_opens_fork(O_RDWR, 0), 0,
             "an exclusive create of a name taken closes the fork its open "
             "opened");
    TEST_int(utest_exclusive_create_closes_its_opens_fork(O_RDONLY, 1), 0,
             "a read-only create on a mount that denies a second writer sends "
             "its open behind it");
    TEST_int(utest_create_waits_for_its_answer(0), 0,
             "a create on a mount that denies a second writer waits for its "
             "answer");
    TEST_int(utest_create_waits_for_its_answer(1), 0,
             "a create on a thread that denies writers waits for its answer");
    TEST_int(utest_create_waits_for_its_answer(2), 0,
             "a create on AFP 2 waits for its answer");
    TEST_int(utest_create_waits_for_its_answer(3), 0,
             "a create on a server other than Netatalk waits for its answer");
    TEST_int(utest_another_clients_object_stays(kFPObjectNotFound, ENOENT, 1),
             0, "a created file whose open finds no file is not deleted");
    TEST_int(utest_another_clients_object_stays(kFPObjectTypeErr, EISDIR, 1),
             0, "a created file whose open finds a folder is not deleted");
    TEST_int(utest_another_clients_object_stays(kFPObjectNotFound, ENOENT, 0),
             0,
             "a created file whose open waited and found no file is not "
             "deleted");
    TEST_int(utest_refused_open_after_its_create(kFPAccessDenied, EACCES), 0,
             "an open refused behind its create deletes the file it made");
    TEST_int(utest_refused_open_after_its_create(kFPDenyConflict, EBUSY), 0,
             "a deny conflict behind its create keeps the file with its mode");
    TEST_int(utest_failed_create_fails_its_open(0), 0,
             "a refused create closes the fork its open opened");
    TEST_int(utest_failed_create_fails_its_open(1), 0,
             "a refused create fails as it says beside a refused open");
    TEST_int(utest_create_without_a_mode_to_set(1), 0,
             "a create that finds a file opens it and sets no mode");
    TEST_int(utest_create_without_a_mode_to_set(0), 0,
             "afpsld's open with O_CREAT sets no mode");
    TEST_int(utest_afpsld_resource_fork_create_sends_its_open_behind(), 0,
             "afpsld's open of a resource fork with O_CREAT sends its open "
             "behind the file's create");
    TEST_int(utest_afpsld_exclusive_create_waits_for_its_create("/file"), 0,
             "afpsld's exclusive open of a name taken sends no open");
    TEST_int(utest_afpsld_exclusive_create_waits_for_its_create(
                 "/.AppleDouble/file"), 0,
             "afpsld's exclusive open of a resource fork's name taken sends "
             "no open");
    TEST_int(utest_created_mode_is_read_into_the_record(0, 0), 0,
             "a created file's mode goes with a read that answers the stat");
    TEST_int(utest_created_mode_is_read_into_the_record(0100660, 0), 0,
             "a created file's record holds the mode the server gave it");
    TEST_int(utest_created_mode_is_read_into_the_record(0, 1), 0,
             "a refused mode leaves the server's in the created file's "
             "record");
    TEST_int(utest_unread_created_mode_leaves_no_record(0), 0,
             "a refused read behind a created mode leaves no record");
    TEST_int(utest_unread_created_mode_leaves_no_record(1), 0,
             "a read without a node ID behind a created mode leaves no "
             "record");
    TEST_int(utest_created_mode_elsewhere_reads_the_ids_first(), 0,
             "a created mode on another server reads the ids first, and "
             "nothing behind");
    TEST_int(utest_created_mode_forgets_the_folders_record(), 0,
             "a created file's mode forgets its folder's record");
    TEST_int(utest_found_file_on_netatalk(0), 0,
             "a create that finds a file opens it and, with O_TRUNC, empties "
             "it");
    TEST_int(utest_found_file_on_netatalk(1), 0,
             "a refused open of a file its create found deletes nothing");
    TEST_int(utest_read_only_create_open_fails_with_erofs(), 0,
             "a create on a read-only volume fails with EROFS and sends "
             "nothing");
    TEST_int(utest_node_without_a_record_is_found_by_its_number(), 0,
             "a getattr by inode without a record goes by the number");
    TEST_int(utest_node_at_another_object_takes_the_fallback(0), 0,
             "a getattr by inode meeting another object takes the fallback");
    TEST_int(utest_node_at_another_object_takes_the_fallback(1), 0,
             "a getattr by inode whose fallback finds nothing is ESTALE");
    TEST_int(utest_number_resolved_by_file_id(kFPObjectTypeErr, 0), 0,
             "a number refused as a directory ID is resolved by FPResolveID");
    TEST_int(utest_number_resolved_by_file_id(kFPObjectNotFound, 0), 0,
             "a number answered no object is resolved by FPResolveID");
    TEST_int(utest_number_resolved_by_file_id(kFPObjectTypeErr, 1), 0,
             "a file FPResolveID does not know is ESTALE");
    TEST_int(utest_open_file_getattr_goes_by_its_fork(0), 0,
             "an open file's getattr goes by its fork or its live record");
    TEST_int(utest_open_file_getattr_goes_by_its_fork(1), 0,
             "an open file's fork without an object takes the fallback");
    TEST_int(utest_getattr_of_an_ended_sessions_fork_goes_as_no_fork(), 0,
             "a getattr by a fork of an ended session goes as for no fork, "
             "on the worker and by the ask");
    TEST_int(utest_node_open_at_a_folder_takes_the_fallback(), 0,
             "an open by inode meeting a folder takes the fallback once");
    TEST_int(utest_compared_node_request_takes_a_lapsed_address(0), 0,
             "a truncation by inode goes to a lapsed record's address");
    TEST_int(utest_compared_node_request_takes_a_lapsed_address(1), 0,
             "a readlink by inode goes to a lapsed record's address");
    TEST_int(utest_replace_walk_asks_a_folder_without_a_record(), 0,
             "a replace's walk asks for a folder the cache does not hold");
    return test_tap_finish();
}
