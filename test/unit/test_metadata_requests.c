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
#include <signal.h>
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
#include "tap.h"

/* The log lines that told of a request timed out. */
static int logged_timeouts;

/*!
 * @brief Drop a log line of the library, counting the timeouts
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  unused
 * @param[in] message   the line
 */
static void discard_log(void *priv, enum logtypes logtype, int loglevel,
                        const char *message)
{
    (void) priv;
    (void) logtype;
    (void) loglevel;

    if (strstr(message, "Timed out waiting ") != NULL) {
        __atomic_add_fetch(&logged_timeouts, 1, __ATOMIC_ACQ_REL);
    }
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = discard_log,
};

/*!
 * @brief An exclusive open of a name taken fails at its soft create
 *
 * The open that went with the create closes the file it found.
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
    fake.inspect = afpCloseFork;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/file", O_RDWR | O_CREAT | O_EXCL, &fp);
    afp_fake_server_stop(&fake);

    if (rc != -EEXIST) {
        return 2;
    }

    return fake.ncommands == 3 && fake.commands[2] == afpCloseFork
           && fake.forks_open == 0 && !fake.inspected ? 0 : 3;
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
        free(fp);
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
        free(fp);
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
 * The open sent with the create does not go again.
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
    } else if (ml_readlink(&fake.volume, "/dir/link", target,
                           sizeof(target)) != -EACCES) {
        ret = 6;
    } else if (ml_symlink(&fake.volume, "target", "/dir/link") != -EACCES) {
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
 * @brief Start a fake server whose folders' node IDs follow their directory
 *
 * A folder in the root answers node ID 30, one below it its directory's
 * plus one. The volume's cache takes the cases' clock.
 *
 * @param[in,out] fake  the fake server, zeroed but for the case's own knobs
 * @returns 0, or -1 when the server cannot start
 */
static int folders_start(struct afp_fake_server *fake)
{
    fake->file_params = 1;
    fake->params_dir = fake->params_dirs == 0;
    fake->params_cnid = 30;
    fake->params_chain = 1;

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    walk_now = 1000;
    fake->volume.cache.clock = walk_clock;
    fake->volume.cache.wall = walk_clock;
    return 0;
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
 * @brief Directories whose records have lapsed are looked up together
 *
 * The first walk of /a/b/c/file is answered a lookup at a time. The records
 * lapsed, the second walk's three lookups are answered once all three wait.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_lapsed_directories_are_looked_up_together(void)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.batch = afpGetFileDirParms;
    fake.batch_after = 3;
    fake.batch_count = 3;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    fake.server->dsi_default_timeout = 1;

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
            || did != 32 || strcmp(name, "file") != 0) {
        ret = 2;
    } else if (afp_fake_server_count(&fake, afpGetFileDirParms) != 3
               || !lookup_of(&fake, 0, AFP_ROOT_DID, "a")
               || !lookup_of(&fake, 1, 30, "b")
               || !lookup_of(&fake, 2, 31, "c")) {
        ret = 3;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;

    if (ret == 0
            && (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
                || did != 32)) {
        ret = 4;
    } else if (ret == 0
               && (afp_fake_server_count(&fake, afpGetFileDirParms) != 6
                   || !lookup_of(&fake, 3, AFP_ROOT_DID, "a")
                   || !lookup_of(&fake, 4, 30, "b")
                   || !lookup_of(&fake, 5, 31, "c"))) {
        ret = 5;
    } else if (ret == 0
               && (!(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "a", &e)
                     & DIR_CACHE_DID) || e.cnid != 30
                   || !(dir_cache_lookup(&fake.volume, 30, "b", &e)
                        & DIR_CACHE_DID) || e.cnid != 31
                   || !(dir_cache_lookup(&fake.volume, 31, "c", &e)
                        & DIR_CACHE_DID) || e.cnid != 32)) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A directory the cache still answers for is not asked for again
 *
 * Of /a/b/c/d/file the record of a is 50 s older than the others. Once it
 * has lapsed and theirs have not, a walk asks for a alone.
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
 * The second walk's first lookup answers a as node 130, where the cache held
 * 30: the two lookups asked from 30 on store nothing.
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
 * A "not found" for the third of three lookups fails the walk and is
 * stored; so is the second's, behind a first directory dated later.
 *
 * @param[in] behind  whether the name is missing from a directory the same
 *                    walk finds dated later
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
 * @brief Lookups that go unanswered fail the walk after one wait
 *
 * The server holds the first of eight lookups sent together. The walk fails
 * once that one's wait is over, and the server has all eight.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unanswered_lookups_fail_after_one_wait(void)
{
    struct afp_fake_server fake;
    struct timespec start;
    struct timespec end;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpGetFileDirParms;
    fake.hold_skip = 8;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    fake.server->dsi_default_timeout = 1;

    if (dir_cache_resolve(&fake.volume, "/a/b/c/d/e/f/g/h/file", &did, name)
            != 0) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;
    clock_gettime(CLOCK_MONOTONIC, &start);
    rc = dir_cache_resolve(&fake.volume, "/a/b/c/d/e/f/g/h/file", &did, name);
    clock_gettime(CLOCK_MONOTONIC, &end);

    if (ret == 0 && rc != -EIO) {
        ret = 3;
    } else if (ret == 0 && (elapsed_ms(&start, &end) < 900
                            || elapsed_ms(&start, &end) >= 5000)) {
        ret = 4;
    }

    afp_fake_server_release(&fake);
    afp_fake_server_stop(&fake);

    if (ret == 0 && afp_fake_server_received(&fake, afpGetFileDirParms) != 16) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A name the volume refuses is asked for after the directory before it
 *
 * A first directory of 300 characters fails with no request. Behind a
 * directory whose record has lapsed, it fails once that one is asked for.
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
 * Of ten lapsed directories, a server that answers once eight lookups wait
 * resolves the path, and one that waits for a ninth leaves the walk to fail.
 *
 * @param[in] together  the lookups the server waits for, 8 or 9
 * @returns 0, or the number of the step that failed
 */
static int utest_eight_lookups_go_together(unsigned int together)
{
    static const char path[] = "/a/b/c/d/e/f/g/h/i/j/file";
    struct afp_fake_server fake;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.batch = afpGetFileDirParms;
    fake.batch_after = 10;
    fake.batch_count = (uint8_t) together;

    if (folders_start(&fake) != 0) {
        return 1;
    }

    fake.server->dsi_default_timeout = 1;

    if (dir_cache_resolve(&fake.volume, path, &did, name) != 0 || did != 39) {
        ret = 2;
    }

    walk_now += DIR_CACHE_DID_TTL + 1;
    rc = dir_cache_resolve(&fake.volume, path, &did, name);

    if (ret == 0 && together == 8
            && (rc != 0 || did != 39
                || afp_fake_server_count(&fake, afpGetFileDirParms) != 20)) {
        ret = 3;
    } else if (ret == 0 && together == 9 && rc != -EIO) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && together == 9
            && afp_fake_server_received(&fake, afpGetFileDirParms) != 18) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A file on the path ends the lookups sent with it
 *
 * The second walk's lookup of b answers a file. The walk fails with
 * ENOTDIR, whatever the lookup of c behind it answers.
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

/*! A walk on a thread of its own, and its result. */
struct walk_call {
    struct afp_volume *volume;
    const char *path;
    unsigned int did;
    int result;
};

/*!
 * @brief Resolve a path, as a walk's thread does
 *
 * @param[in,out] arg  the walk, whose result and did receive the call's
 * @returns NULL
 */
static void *walk_path(void *arg)
{
    struct walk_call *w = arg;
    char name[AFPC_MAX_NAME_BYTES];
    w->result = dir_cache_resolve(w->volume, w->path, &w->did, name);
    return NULL;
}

/*!
 * @brief A lookup's answer that a removal overtook is not stored
 *
 * The server holds the second walk's lookups while a name is removed from
 * the directory b is in: the answer for b stores no record.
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
    walk.volume = &fake.volume;
    walk.path = "/a/b/c/file";
    walk.did = 0;
    walk.result = 1;

    if (pthread_create(&thread, NULL, walk_path, &walk) != 0) {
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
 * Every folder is dated a second later. The answer for a drops its child
 * folders, the answer for b is stored, and a third walk asks nothing.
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
 * The server answers the second walk's lookup of b without the node ID
 * asked for. The walk fails with EIO and stores nothing for b.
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

/*! An FPZzzzz sent apart, for the caller to collect. */
struct other_apart {
    struct afp_server *server;
    struct dsi_request request;
    struct {
        struct dsi_header header;
        uint8_t command;
        uint8_t pad;
        uint32_t reserved;
    } __attribute__((__packed__)) frame;
    int result;
};

/*!
 * @brief Send an FPZzzzz apart, on the calling thread
 *
 * @param[in,out] arg  the request, whose result receives the send's
 * @returns NULL
 */
static void *send_zzzzz_apart(void *arg)
{
    struct other_apart *o = arg;
    struct dsi_header header;
    afpc_dsi_setup_header(o->server, &header, DSI_DSICommand);
    memcpy(&o->frame.header, &header, sizeof(header));
    o->frame.command = afpZzzzz;
    o->frame.pad = 0;
    o->frame.reserved = 0;
    o->result = afpc_dsi_send_async(o->server, &o->request,
                                    (char *) &o->frame, sizeof(o->frame), 30,
                                    afpZzzzz, NULL, NULL);
    return NULL;
}

/*!
 * @brief Leave another thread's FPZzzzz unanswered on a session
 *
 * @param[out] o       the request
 * @param[in]  server  the session's server
 * @returns 0 once the request is written, -1 otherwise
 */
static int other_thread_asks(struct other_apart *o, struct afp_server *server)
{
    pthread_t thread;
    memset(o, 0, sizeof(*o));
    o->server = server;
    o->result = 1;

    if (pthread_create(&thread, NULL, send_zzzzz_apart, o) != 0) {
        return -1;
    }

    pthread_join(thread, NULL);
    return o->result == 0 ? 0 : -1;
}

/*!
 * @brief Start a server of a replay cache of two, with /a/b/c lapsed
 *
 * The server answers nothing from the first FPZzzzz on until the client has
 * found its replay cache full.
 *
 * @param[out] fake  the fake server
 * @returns 0, 1 where the server did not start, or 2 where the walk failed
 */
static int lapsed_at_a_full_cache(struct afp_fake_server *fake)
{
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    memset(fake, 0, sizeof(*fake));
    fake->hold = afpZzzzz;
    fake->hold_full = 1;

    if (folders_start(fake) != 0) {
        return 1;
    }

    fake->server->supports_replay_cache = 1;
    fake->server->replay_cache_size = 2;

    if (dir_cache_resolve(&fake->volume, "/a/b/c/file", &did, name) != 0) {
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

/*!
 * @brief A lookup the replay cache has no place for is asked for next
 *
 * With room for two and another thread's request unanswered, the second of
 * three lookups finds no place, and the first alone is asked.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_lookup_without_a_place_is_asked_next(void)
{
    static const unsigned int dids[3] = { AFP_ROOT_DID, 30, 31 };
    static const char *const names[3] = { "a", "b", "c" };
    struct afp_fake_server fake;
    struct other_apart other;
    struct afp_dirent entries[3];
    int results[3] = { 1, 1, 1 };
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = lapsed_at_a_full_cache(&fake);

    if (ret != 0) {
        return ret;
    }

    if (other_thread_asks(&other, fake.server) != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (ll_fetch_entries(&fake.volume, dids, names, 3, entries, results) != 1
            || results[0] != 0 || entries[0].cnid != 30
            || results[1] != -EAGAIN
            || fake.server->stats.replay_cache_full != 1) {
        ret = 4;
    } else if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
               || did != 32) {
        ret = 5;
    }

    if (afpc_dsi_wait(other.server, &other.request) != 0 && ret == 0) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A walk that finds no place for a lookup asks for the rest next
 *
 * A walk of three directories finds no place for its second lookup: it
 * asks for the first alone, then for the other two.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_walk_without_a_place_asks_for_the_rest_next(void)
{
    struct afp_fake_server fake;
    struct other_apart other;
    unsigned int before;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = lapsed_at_a_full_cache(&fake);

    if (ret != 0) {
        return ret;
    }

    before = afp_fake_server_count(&fake, afpGetFileDirParms);

    if (other_thread_asks(&other, fake.server) != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
            || did != 32) {
        ret = 4;
    } else if (fake.server->stats.replay_cache_full != 1
               || afp_fake_server_count(&fake, afpGetFileDirParms)
               != before + 3U) {
        ret = 5;
    }

    if (afpc_dsi_wait(other.server, &other.request) != 0 && ret == 0) {
        ret = 6;
    }

    if (ret == 0 && !walked_abc_last(&fake)) {
        ret = 7;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A walk's first lookup without a place goes waited for
 *
 * With the walking thread's own two requests unanswered, the walk's first
 * lookup finds no place: it goes waited for, and the other two next.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_first_lookup_without_a_place_goes_waited_for(void)
{
    struct afp_fake_server fake;
    struct other_apart own[2];
    unsigned int before;
    unsigned int sent = 0;
    unsigned int did = 0;
    char name[AFPC_MAX_NAME_BYTES];
    int ret = lapsed_at_a_full_cache(&fake);

    if (ret != 0) {
        return ret;
    }

    before = afp_fake_server_count(&fake, afpGetFileDirParms);

    while (sent < 2 && ret == 0) {
        memset(&own[sent], 0, sizeof(own[sent]));
        own[sent].server = fake.server;
        own[sent].result = 1;
        send_zzzzz_apart(&own[sent]);

        if (own[sent].result != 0) {
            ret = 3;
        } else {
            sent++;
        }
    }

    if (ret == 0
            && (dir_cache_resolve(&fake.volume, "/a/b/c/file", &did, name) != 0
                || did != 32)) {
        ret = 4;
    } else if (ret == 0
               && (fake.server->stats.replay_cache_full != 1
                   || afp_fake_server_count(&fake, afpGetFileDirParms)
                   != before + 3U)) {
        ret = 5;
    }

    for (unsigned int i = 0; i < sent; i++) {
        if (afpc_dsi_wait(fake.server, &own[i].request) != 0 && ret == 0) {
            ret = 6;
        }
    }

    if (ret == 0 && !walked_abc_last(&fake)) {
        ret = 7;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*! A directory a listing case lists, and the requests it takes */
struct listing_case {
    /*! the directory's files */
    uint32_t entries;
    /*! the requests the server answers at once first */
    uint8_t held_after;
    /*! the requests it then answers only once all of them wait, or 0 */
    uint8_t held;
    /*! the requests the server's replay cache holds, or 0 for no cache */
    unsigned int room;
    /*! the times the listing finds that cache full, which the server waits
     * for before it answers the third page, or 0 */
    unsigned int full;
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
    /*! the entries the server counts for the directory when asked, or 0 for
     * a server that names no such directory */
    uint16_t asked;
    /*! 1 for a server that answers the first page only once the count is
     * asked for too */
    int beside;
    /*! 1 to keep the first page's answer, not the third's, until the
     * listing has found the replay cache full */
    int full_first;
    /*! 1 for a caller with a request of its own unanswered, whose answer
     * the server keeps until the listing has found the replay cache full */
    int own;
    /*! the FPGetFileDirParms requests the listing takes */
    unsigned int params;
    /*! 1 to list the volume's root */
    int root;
    /*! 1 for a session of AFP 3.0 */
    int afp30;
    /*! the requests the listing takes, or 0 for a listing that fails */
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
 * @returns 1 when the first FPGetFileDirParms the server received names that
 *          directory and asks for its offspring count alone, 0 otherwise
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
            return request[8] == 0 && request[9] == 0
                   && request[10] == (kFPOffspringCountBit >> 8)
                   && request[11] == (kFPOffspringCountBit & 0xff)
                   && lookup_of(fake, i, did, name);
        }
    }

    return 0;
}

/*!
 * @brief A listing gives every entry once, in order, in the requests counted
 *
 * A directory whose replies hold 200 short names each, on a server that
 * places a request as afpd up to 4.6.1 does.
 *
 * @param[in] c  the directory and the requests it takes
 * @returns 0, or the number of the step that failed
 */
static int utest_listing_is_whole_in_the_requests_counted(
    const struct listing_case *c)
{
    static struct afp_versions afp30 = { "AFP3.0", 30 };
    const char *listed = c->root ? "" : "dir";
    const uint32_t did = c->root ? AFP_ROOT_DID : AFP_FAKE_SERVER_LISTED_DID;
    const uint8_t command = c->afp30 ? afpEnumerateExt : afpEnumerateExt2;
    struct afp_fake_server fake;
    struct other_apart own;
    struct afp_listing l;
    struct afp_dirent e;
    char name[101];
    struct timespec start;
    struct timespec end;
    int timeouts;
    int ret = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    memset(&own, 0, sizeof(own));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = c->entries;
    fake.listing_page = 200;
    fake.listing_long = c->longer;
    fake.listing_fat = c->fat;
    fake.listing_unlisted = c->unlisted;
    fake.listing_gone = c->gone;
    fake.listing_twin = c->twin;
    fake.listing_same = c->same;
    fake.listing_over = c->over;
    fake.listing_counted = c->asked;
    fake.listing_beside = (uint8_t) c->beside;
    fake.batch = afpEnumerateExt2;
    fake.batch_after = c->held_after;
    fake.batch_count = c->held;

    if (c->full) {
        fake.hold = c->own ? afpZzzzz : afpEnumerateExt2;
        fake.hold_skip = c->own || c->full_first ? 0 : 2;
        fake.hold_full = c->full;
    }

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (c->room) {
        fake.server->supports_replay_cache = 1;
        fake.server->replay_cache_size = c->room;
    }

    if (c->afp30) {
        fake.server->using_version = &afp30;
    }

    /* A page the server holds back waits a second. */
    if (c->held || c->beside) {
        fake.server->dsi_default_timeout = 1;
    }

    if (c->own) {
        own.server = fake.server;
        own.result = 1;
        send_zzzzz_apart(&own);
    }

    timeouts = __atomic_load_n(&logged_timeouts, __ATOMIC_ACQUIRE);
    clock_gettime(CLOCK_MONOTONIC, &start);
    rc = ll_readdir(&fake.volume, AFP_ROOT_DID, listed,
                    c->counted ? (int) c->counted : -1, &l);
    clock_gettime(CLOCK_MONOTONIC, &end);

    /* The caller's own request is answered once the listing has found no
     * place beside it. */
    if (c->own && (own.result != 0
                   || afpc_dsi_wait(fake.server, &own.request) != 0)) {
        afp_listing_free(&l);
        afp_fake_server_stop(&fake);
        return 9;
    }

    /* A listing that fails leaves no page asked for on the queue, and
     * is done after one page's wait, a second here, and no sooner. */
    if (c->requests == 0) {
        pthread_mutex_lock(&fake.server->request_queue_mutex);
        rc = rc == -EIO && fake.server->command_requests == NULL
             && elapsed_ms(&start, &end) >= 900
             && elapsed_ms(&start, &end) < 3000 ? 0 : 2;
        pthread_mutex_unlock(&fake.server->request_queue_mutex);
        afp_listing_free(&l);
        afp_fake_server_stop(&fake);

        /* The server saw every page but the one that had no place. */
        if (rc == 0 && afp_fake_server_received(&fake, command)
                != c->held_after + c->held - 1U) {
            rc = 5;
        }

        /* One timeout is logged: only the unanswered page was waited for. */
        if (rc == 0 && __atomic_load_n(&logged_timeouts, __ATOMIC_ACQUIRE)
                != timeouts + 1) {
            rc = 10;
        }

        return rc;
    }

    if (rc != 0) {
        ret = 2;
    } else if (l.count != c->entries) {
        ret = 3;
    }

    for (uint32_t i = 0; ret == 0 && i < l.count; i++) {
        const uint32_t named = i + 1 == c->same ? 1 : i + 1;
        afp_fake_server_listed_name(name, named,
                                    c->longer && named >= c->longer ? 100 : 6);

        if (strcmp(l.pool + l.entries[i].name_off, name) != 0) {
            ret = 4;
        }
    }

    /* A second name of one object carries that object's node ID, and a
     * second object under one name its own. */
    if (ret == 0 && c->twin
            && l.entries[c->twin - 1].cnid != l.entries[0].cnid) {
        ret = 8;
    } else if (ret == 0 && c->same
               && l.entries[c->same - 1].cnid == l.entries[0].cnid) {
        ret = 8;
    }

    if (ret == 0
            && (afp_fake_server_count(&fake, command) != c->requests
                || (c->afp30
                    && afp_fake_server_count(&fake, afpEnumerateExt2) != 0)
                || (c->full
                    && fake.server->stats.replay_cache_full != c->full))) {
        ret = 5;
    }

    /* The count is asked for once, beside the first page, or not at all,
     * and its answer holds the listing no longer than a reply does. */
    if (ret == 0
            && (afp_fake_server_count(&fake, afpGetFileDirParms) != c->params
                || (c->params && elapsed_ms(&start, &end) >= 3000))) {
        ret = 7;
    }

    /* The count asked for is the listed directory's, not its parent's. */
    if (ret == 0 && c->params
            && !count_asked_of(&fake, AFP_ROOT_DID, listed)) {
        ret = 11;
    }

    /* The last entry joined the cache with its page, of a listing the
     * cache takes whole. */
    if (ret == 0 && c->entries <= DIR_CACHE_MAX_ENTRIES / 2
            && (!(dir_cache_lookup(&fake.volume, did, name, &e)
                  & DIR_CACHE_DID) || e.cnid != 1000U + c->entries)) {
        ret = 6;
    }

    afp_listing_free(&l);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A listing after the client's change in a directory asks for the count
 *
 * The cache holds the directory's count until the client removes a name
 * there: the next listing asks for the count beside its first page.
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
    fake.listing_entries = 2000;
    fake.listing_page = 200;
    fake.listing_counted = 2000;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    count_directory(&fake, 2000);

    if (ml_list_directory(&fake.volume, "/dir", &l) != 0 || l.count != 2000
            || afp_fake_server_count(&fake, afpGetFileDirParms) != 0
            || afp_fake_server_count(&fake, afpEnumerateExt2) != 14) {
        ret = 2;
    }

    afp_listing_free(&l);
    dir_cache_remove(&fake.volume, AFP_FAKE_SERVER_LISTED_DID, "removed");

    if (ret == 0
            && (ml_list_directory(&fake.volume, "/dir", &l) != 0
                || l.count != 2000
                || afp_fake_server_count(&fake, afpGetFileDirParms) != 1
                || afp_fake_server_count(&fake, afpEnumerateExt2) != 28)) {
        ret = 3;
    }

    afp_listing_free(&l);
    afp_fake_server_stop(&fake);
    return ret;
}

/*! A listing on a thread of its own, and its result. */
struct listing_call {
    struct afp_volume *volume;
    struct afp_listing l;
    int held;  /*!< the entries the caller holds for the directory */
    int result;
};

/*!
 * @brief List the fake server's directory, as a listing's thread does
 *
 * @param[in,out] arg  the listing, whose result receives the call's
 * @returns NULL
 */
static void *list_directory(void *arg)
{
    struct listing_call *c = arg;
    c->result = ll_readdir(c->volume, AFP_ROOT_DID, "dir", c->held, &c->l);
    return NULL;
}

/*!
 * @brief A page asked for ahead that a removal overtook stores no entry
 *
 * The server holds the fifth page while a name is removed from the
 * directory: its entries are listed and stay out of the cache.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_overtaken_page_is_not_stored(void)
{
    struct afp_fake_server fake;
    struct listing_call listing;
    struct afp_dirent e;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&listing, 0, sizeof(listing));
    fake.listing_entries = 2000;
    fake.listing_page = 200;
    fake.hold = afpEnumerateExt2;
    fake.hold_skip = 4;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    listing.volume = &fake.volume;
    listing.held = 2000;
    listing.result = 1;

    if (pthread_create(&thread, NULL, list_directory, &listing) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    dir_cache_remove(&fake.volume, AFP_FAKE_SERVER_LISTED_DID, "elsewhere");
    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && (listing.result != 0 || listing.l.count != 2000)) {
        ret = 4;
    } else if (ret == 0
               && (dir_cache_lookup(&fake.volume, AFP_FAKE_SERVER_LISTED_DID,
                                    "e00750", &e) != 0
                   || !(dir_cache_lookup(&fake.volume,
                                         AFP_FAKE_SERVER_LISTED_DID, "e00450",
                                         &e) & DIR_CACHE_DID)
                   || !(dir_cache_lookup(&fake.volume,
                                         AFP_FAKE_SERVER_LISTED_DID, "e01500",
                                         &e) & DIR_CACHE_DID))) {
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
        free(fp);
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
    } else if (ml_create(&fake.volume, "/file", 0644, O_RDONLY | O_CREAT,
                         &fp) != -EROFS) {
        ret = 13;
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
    afp_server_set_suspended(fake.server, 1);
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
        afp_server_set_suspended(fake.server, 1);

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

    if (ml_chown(&fake.volume, "/dir/file", shown, (gid_t) -1) != 0) {
        ret = 2;
    } else if (ml_chown(&fake.volume, "/dir/file", shown + 1, (gid_t) -1)
               != -EPERM) {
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
        free(fp);
    }

    afp_fake_server_stop(&fake);
    return rc == -EISDIR && fake.ncommands == 1 ? 0 : 2;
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
        free(fp);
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
        ml_set_created_mode(&fake.volume, "/file", 0640);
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

    rc = ml_chown(&fake.volume, "/file", 1001, (gid_t) -1);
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
        free(fp);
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
        free(fp);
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
        free(fp);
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
    rc = ml_chown(&fake.volume, "/file", 1001, (gid_t) -1);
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
        free(fp);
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
        free(fp);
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
    struct afp_file_info fork;
    int listed;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    memset(&fork, 0, sizeof(fork));
    fork.resource = resource ? AFP_META_RESOURCE : 0;
    add_opened_fork(&fake.volume, &fork);
    ml_close(&fake.volume, &fork);
    listed = fake.volume.open_forks != NULL;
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
    rc = ml_chown(&fake.volume, "/dir", 1001, (gid_t) -1);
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
    rc = ml_chown(&fake.volume, "/dir", 1001, 1002);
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
 * A read of the file goes with the set.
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
    ml_set_created_mode(&fake.volume, "/file", 0600);
    afp_fake_server_stop(&fake);

    for (unsigned int i = 0; i < fake.ncommands; i++) {
        reads += fake.commands[i] == afpGetFileDirParms;
    }

    return reads == 2 && fake.commands[1] == afpSetFileDirParms
           && fake.set_bitmap == kFPUnixPrivsBit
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
 * @brief Close a file's record and free it
 *
 * @param[in,out] volume  the record's volume
 * @param[in,out] fp      the record, or NULL
 */
static void close_record(struct afp_volume *volume, struct afp_file_info *fp)
{
    if (fp != NULL) {
        ml_close(volume, fp);
        free(fp);
    }
}

/*!
 * @brief Store the absence of /file that the kernel's lookup before a create
 *        leaves, on a cache whose stopped clock lets only the create end it
 *
 * @param[in,out] fake  the started fake server
 */
static void lookup_found_no_file(struct afp_fake_server *fake)
{
    walk_now = 1000;
    fake->volume.cache.clock = walk_clock;
    dir_cache_insert_negative(&fake->volume, AFP_ROOT_DID, "file",
                              dir_cache_changes(&fake->volume));
}

/*! A create of /file on a thread of its own, and its result. */
struct create_call {
    struct afp_volume *volume;
    mode_t mode;
    int flags;
    struct afp_file_info *fp;
    int result;
};

/*!
 * @brief Create and open /file, as a create's thread does
 *
 * @param[in,out] arg  the create, whose fp and result receive the call's
 * @returns NULL
 */
static void *create_file(void *arg)
{
    struct create_call *c = arg;
    c->result = ml_create(c->volume, "/file", c->mode, c->flags, &c->fp);
    return NULL;
}

/*!
 * @brief Run a create on its thread while the server sets a request aside,
 *        until a request of the command named arrives
 *
 * @param[in,out] fake     the started fake server, with its hold set
 * @param[in,out] create   the create
 * @param[in]     command  the command whose request is to arrive meanwhile
 * @returns 0, or -1 when the thread, the hold or the request fails
 */
static int create_beside_held(struct afp_fake_server *fake,
                              struct create_call *create, uint8_t command)
{
    pthread_t thread;
    int ret = 0;

    if (pthread_create(&thread, NULL, create_file, create) != 0) {
        return -1;
    }

    if (afp_fake_server_wait_held(fake) != 0
            || !afp_fake_server_count_becomes(fake, command, 1)) {
        ret = -1;
    }

    afp_fake_server_release(fake);
    pthread_join(thread, NULL);
    return ret;
}

/*!
 * @brief A create's open goes out before the create is answered, from AFP
 *        3.0 on, and nothing else with them
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_create_sends_its_open_with_it(void)
{
    static struct afp_versions afp30 = { "AFP3.0", 30 };
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0644, .flags = O_RDWR | O_CREAT,
        .result = 1
    };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpCreateFile;
    fake.hold_aside = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->using_version = &afp30;

    if (create_beside_held(&fake, &create, afpOpenFork) != 0) {
        ret = 2;
    } else if (create.result != 0 || !create.fp->created) {
        ret = 3;
    }

    close_record(&fake.volume, create.fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && (fake.ncommands != 3 || fake.commands[1] != afpOpenFork
                     || fake.commands[2] != afpCloseFork)) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A file the create made is not truncated
 *
 * An open with O_CREAT and O_TRUNC of a free name sends no FPSetForkParms,
 * as the new file is empty.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_created_file_is_not_truncated(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_create(&fake.volume, "/file", 0644, O_WRONLY | O_CREAT | O_TRUNC,
                  &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);
    return afp_fake_server_received(&fake, afpSetForkParms) == 0 ? 0 : 3;
}

/*!
 * @brief The open sent with a create asks the server for what an open sent
 *        alone asks
 *
 * Both open the data fork; Netatalk is asked for its length, and a server
 * that copies files for the node ID.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_flight_open_asks_as_any_open(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned char asked[2][3] = { { 0, 0, 0 }, { 0, 0, 0 } };
    const uint16_t both = htons(kFPExtDataForkLenBit | kFPNodeIDBit);
    unsigned int opens = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    fake.server->flags |= kSupportsCopyfile;

    if (ml_create(&fake.volume, "/made", 0644, O_RDWR | O_CREAT, &fp) != 0) {
        ret = 2;
    } else {
        close_record(&fake.volume, fp);
        fp = NULL;

        if (ml_open(&fake.volume, "/there", O_RDWR, &fp) != 0) {
            ret = 3;
        }

        close_record(&fake.volume, fp);
    }

    afp_fake_server_stop(&fake);

    /* The bitmap follows the command, the fork's type and the two IDs. */
    for (unsigned int i = 0; i < fake.ncommands && opens < 2; i++) {
        if (fake.commands[i] == afpOpenFork) {
            asked[opens][0] = fake.requests[i][1];
            memcpy(asked[opens++] + 1, fake.requests[i] + 8, 2);
        }
    }

    /* Both name the data fork and ask for its length and its node ID. */
    if (ret == 0 && (opens != 2 || memcmp(asked[0], asked[1], 3) != 0
                     || asked[0][0] != AFP_FORKTYPE_DATA
                     || memcmp(asked[0] + 1, &both, sizeof(both)) != 0)) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A create of an AppleDouble pseudo-file opens it and creates nothing
 *
 * The pseudo-file comes with its file: an exclusive create of a resource
 * fork's name sends the open of that fork and no FPCreateFile.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pseudo_file_create_opens_it(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int i;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_create(&fake.volume, "/.AppleDouble/file", 0644,
                   O_RDWR | O_CREAT | O_EXCL, &fp);
    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    for (i = 0; i < fake.ncommands && fake.commands[i] != afpOpenFork; i++);

    return afp_fake_server_received(&fake, afpCreateFile) == 0
           && i < fake.ncommands
           && fake.requests[i][1] == AFP_FORKTYPE_RESOURCE ? 0 : 3;
}

/*!
 * @brief A create of the server icon is refused before any open
 *
 * The icon opens for reading, so the refusal is the create's own.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_create_of_the_server_icon_is_refused(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_create(&fake.volume, "/.servericon", 0644, O_RDONLY | O_CREAT,
                   &fp);
    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (rc != -EPERM) {
        return 2;
    }

    return afp_fake_server_received(&fake, afpOpenFork) == 0 ? 0 : 3;
}

/*!
 * @brief The stat after a create takes the record of the read sent with the
 *        mode's set
 *
 * The read asks for what a lookup asks for. A read without a node ID or cut
 * behind it, and a volume without UNIX privileges, leave the stat to ask.
 *
 * @param[in] privileges  whether the volume has UNIX privileges
 * @param[in] lacking     1 for a read without a node ID, 2 for one that ends
 *                        behind its node ID, 0 for a whole one
 * @returns 0, or the number of the step that failed
 */
static int utest_stat_after_a_create(int privileges, int lacking)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    /* A mount's mode carries the type; a cut read would seem to show 0000. */
    const mode_t mode = S_IFREG | (lacking == 2 ? 0 : 0600);
    unsigned int reads;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = privileges
                              ? VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX : 0;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.file_params = 1;
    fake.params_cnid = 1;
    fake.params_no_id = lacking == 1;
    fake.params_cut = lacking == 2;
    fake.echo_ids = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    lookup_found_no_file(&fake);

    if (ml_create(&fake.volume, "/file", mode, O_RDWR | O_CREAT, &fp) != 0) {
        ret = 2;
    } else {
        reads = afp_fake_server_count(&fake, afpGetFileDirParms);

        if (ml_getattr(&fake.volume, "/file", &st) != 0
                || !S_ISREG(st.st_mode)) {
            ret = 3;
        } else if (afp_fake_server_count(&fake, afpGetFileDirParms)
                   != reads + (privileges && !lacking ? 0U : 1U)) {
            ret = 4;
        } else if (privileges && (st.st_mode & 07777) != (mode & 07777)) {
            ret = 5;
        } else if (ml_getattr(&fake.volume, "/other", &st) != 0) {
            ret = 6;
        }

        close_record(&fake.volume, fp);
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && privileges
            && (fake.ncommands < 4 || fake.commands[2] != afpSetFileDirParms
                || fake.commands[3] != afpGetFileDirParms)) {
        ret = 7;
    } else if (ret == 0 && privileges) {
        unsigned int last = fake.ncommands;

        while (last > 4 && fake.commands[last - 1] != afpGetFileDirParms) {
            last--;
        }

        /* The two bitmaps follow the command, a pad and the two IDs. */
        if (last <= 4 || memcmp(fake.requests[3] + 8,
                                fake.requests[last - 1] + 8, 4) != 0) {
            ret = 8;
        }
    }

    return ret;
}

/*!
 * @brief A created mode the server refuses is sent once, and the file
 *        opens with the server's mode
 *
 * The read sent with the set shows the server's mode, not the one asked
 * for, and keeps no record: the stat after asks the server.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_created_mode_keeps_no_record(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    unsigned int reads;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.file_params = 1;
    fake.params_cnid = 1;
    fake.refuse_privs = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");

    if (ml_create(&fake.volume, "/file", 0600, O_RDWR | O_CREAT, &fp) != 0) {
        ret = 2;
    } else {
        reads = afp_fake_server_count(&fake, afpGetFileDirParms);

        if (afp_fake_server_count(&fake, afpSetFileDirParms) != 1) {
            ret = 3;
        } else if (ml_getattr(&fake.volume, "/file", &st) != 0
                   || (st.st_mode & 07777) != 0644
                   || afp_fake_server_count(&fake, afpGetFileDirParms)
                   != reads + 1) {
            ret = 4;
        }

        close_record(&fake.volume, fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A created mode whose read the server refuses sends the set and the
 *        read once
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_mode_read_goes_once(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.refuse = afpGetFileDirParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");

    if (ml_create(&fake.volume, "/file", 0600, O_RDWR | O_CREAT, &fp) != 0) {
        ret = 2;
    } else if (afp_fake_server_count(&fake, afpSetFileDirParms) != 1) {
        ret = 3;
    }

    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && afp_fake_server_received(&fake, afpGetFileDirParms) != 1) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A read the server answers before the mode's set keeps no record
 *
 * The server sets the set aside and answers the read behind it with the
 * create's mode, not the one asked for: the stat after asks the server.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_before_the_set_keeps_no_record(void)
{
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0600, .flags = O_RDWR | O_CREAT,
        .result = 1
    };
    struct stat st;
    unsigned int reads;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.hold = afpSetFileDirParms;
    fake.hold_aside = 1;
    fake.file_params = 1;
    fake.params_cnid = 1;
    fake.echo_ids = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");

    if (create_beside_held(&fake, &create, afpGetFileDirParms) != 0) {
        ret = 2;
    } else if (create.result != 0) {
        ret = 3;
    } else {
        reads = afp_fake_server_count(&fake, afpGetFileDirParms);

        if (ml_getattr(&fake.volume, "/file", &st) != 0
                || afp_fake_server_count(&fake, afpGetFileDirParms)
                != reads + 1 || (st.st_mode & 07777) != 0600) {
            ret = 4;
        }
    }

    close_record(&fake.volume, create.fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A created mode's read that a removal, a change or another reply
 *        overtook is not stored, and the file's other name is forgotten
 *
 * The server holds the set and its read while the change comes; the stat
 * after asks the server.
 *
 * @param[in] how  0 a removal in the folder, 4 one in another, 1 a change at
 *                 the name, 2 or 3 a reply stored before or after the read
 * @returns 0, or the number of the step that failed
 */
static int utest_overtaken_mode_read_is_not_stored(int how)
{
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0600, .flags = O_RDWR | O_CREAT,
        .result = 1
    };
    struct afp_dirent before;
    struct stat st;
    pthread_t thread;
    unsigned int reads;
    uint64_t later = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.hold = afpSetFileDirParms;
    fake.file_params = 1;
    fake.params_cnid = 1;
    fake.echo_ids = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    /* The cache's clock stands still, so no record lapses with time. */
    walk_now = 1000;
    fake.volume.cache.clock = walk_clock;
    /* The file as the server shows it before the set, by its node ID. */
    memset(&before, 0, sizeof(before));
    before.cnid = 1;
    before.valid = kFPNodeIDBit | kFPUnixPrivsBit;
    before.unixprivs.permissions = S_IFREG | 0644;
    dir_cache_upsert(&fake.volume, AFP_ROOT_DID, "FILE", &before,
                     dir_cache_changes(&fake.volume));

    if (!(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "FILE", &before)
            & DIR_CACHE_STAT)) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (how == 4) {
        /* The same node ID under a name of another folder. */
        dir_cache_upsert(&fake.volume, AFP_ROOT_DID + 15, "link", &before,
                         dir_cache_changes(&fake.volume));
    }

    if (pthread_create(&thread, NULL, create_file, &create) != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    }

    /* A lookup numbered after the set's read, answered before the set. */
    later = dir_cache_changes(&fake.volume);

    if (how == 0) {
        dir_cache_remove(&fake.volume, AFP_ROOT_DID, "elsewhere");
    } else if (how == 4) {
        dir_cache_remove(&fake.volume, AFP_ROOT_DID + 15, "link");
    } else if (how == 1) {
        dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "file", 0);
    } else if (how == 2) {
        dir_cache_upsert(&fake.volume, AFP_ROOT_DID, "file", &before, later);

        if (ret == 0 && !(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "file",
                                           &before) & DIR_CACHE_STAT)) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (how == 3) {
        dir_cache_upsert(&fake.volume, AFP_ROOT_DID, "file", &before, later);
    }

    if (ret == 0 && create.result != 0) {
        ret = 6;
    } else if (ret == 0) {
        reads = afp_fake_server_count(&fake, afpGetFileDirParms);

        if (ml_getattr(&fake.volume, "/file", &st) != 0
                || afp_fake_server_count(&fake, afpGetFileDirParms)
                != reads + 1 || (st.st_mode & 07777) != 0600) {
            ret = 7;
        } else if (dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "FILE",
                                    &before) & DIR_CACHE_STAT) {
            ret = 8;
        }
    }

    close_record(&fake.volume, create.fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A created mode's set forgets the parameters the cache holds for
 *        the file under another name
 *
 * The read's node ID finds the other name, whether the read is kept or not.
 *
 * @param[in] kept  whether the set's read shows the mode asked for
 * @returns 0, or the number of the step that failed
 */
static int utest_created_mode_forgets_the_other_names(int kept)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_dirent other;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&other, 0, sizeof(other));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.file_params = 1;
    fake.params_cnid = 1;
    fake.echo_ids = kept ? 1 : 0;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    /* The cache's clock stands still, so no record lapses with time. */
    walk_now = 1000;
    fake.volume.cache.clock = walk_clock;
    /* The node ID the server gives the file, under a name of another case. */
    other.cnid = 1;
    other.valid = kFPNodeIDBit | kFPUnixPrivsBit;
    other.unixprivs.permissions = S_IFREG | 0644;
    dir_cache_upsert(&fake.volume, AFP_ROOT_DID, "FILE", &other,
                     dir_cache_changes(&fake.volume));

    if (!(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "FILE", &other)
            & DIR_CACHE_STAT)) {
        ret = 2;
    } else if (ml_create(&fake.volume, "/file", 0600, O_RDWR | O_CREAT, &fp)
               != 0) {
        ret = 3;
    } else if (dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "FILE", &other)
               & DIR_CACHE_STAT) {
        ret = 4;
    }

    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief An open sent with its create that finds no file goes again
 *
 * The first open finds no file, as one carried out before its create does;
 * the second opens the file made or found.
 *
 * @param[in] found  whether the create finds a file at the name
 * @returns 0, or the number of the step that failed
 */
static int utest_open_finding_no_file_goes_again(int found)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.opens_missing = 1;
    fake.name_taken = found ? 1 : 0;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_create(&fake.volume, "/a", 0644, O_RDWR | O_CREAT, &fp) != 0) {
        ret = 2;
    }

    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && (afp_fake_server_received(&fake, afpCreateFile) != 1
                     || afp_fake_server_received(&fake, afpOpenFork) != 2
                     || afp_fake_server_received(&fake, afpDelete) != 0)) {
        ret = 3;
    }

    return ret;
}

/*!
 * @brief A create on a mount that denies a second writer sends its open
 *        only behind the create's answer
 *
 * An exclusive create of a name taken, or a create the server refuses,
 * opens nothing and ends the name's cached absence.
 *
 * @param[in] exclusive  whether the create is exclusive
 * @returns 0, or the number of the step that failed
 */
static int utest_deny_write_create_keeps_its_requests(int exclusive)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_dirent e;
    int absent;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_DENY_WRITE;
    fake.name_taken = exclusive ? 1 : 0;
    fake.refuse = exclusive ? 0 : afpCreateFile;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    lookup_found_no_file(&fake);
    rc = ml_create(&fake.volume, "/file", 0644,
                   O_RDWR | O_CREAT | (exclusive ? O_EXCL : 0), &fp);
    absent = dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "file", &e)
             & DIR_CACHE_NEGATIVE;
    afp_fake_server_stop(&fake);

    if (rc != (exclusive ? -EEXIST : -EACCES)) {
        return 2;
    }

    if (fake.ncommands != 1) {
        return 3;
    }

    return absent ? 4 : 0;
}

/*!
 * @brief A create the server refuses closes the fork its open opened before
 *        it lets go of the volume's open lock
 *
 * The server holds the close's answer: the lock is still read-held. Once the
 * create is back the lock is free.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_create_closes_under_the_open_lock(void)
{
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0644, .flags = O_RDWR | O_CREAT,
        .result = 1
    };
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpCreateFile;
    fake.hold = afpCloseFork;
    fake.inspect = afpCloseFork;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (pthread_create(&thread, NULL, create_file, &create) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else if (pthread_rwlock_trywrlock(&fake.volume.open_lock) == 0) {
        pthread_rwlock_unlock(&fake.volume.open_lock);
        ret = 4;
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    /* The create has let the lock go: a rename can take it. */
    if (ret == 0) {
        if (pthread_rwlock_trywrlock(&fake.volume.open_lock) != 0) {
            ret = 5;
        } else {
            pthread_rwlock_unlock(&fake.volume.open_lock);
        }
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && create.result != -EACCES) {
        ret = 6;
    } else if (ret == 0 && (fake.ncommands != 3
                            || fake.commands[2] != afpCloseFork
                            || fake.forks_open != 0 || fake.inspected)) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief The open behind a create on a mount that denies a second writer
 *        opens the file, and the create ends the name's absence
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_deny_write_create_opens_its_file(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_dirent e;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_DENY_WRITE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    lookup_found_no_file(&fake);

    if (ml_create(&fake.volume, "/file", 0644, O_RDWR | O_CREAT | O_EXCL,
                  &fp) != 0) {
        ret = 2;
    } else if (dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "file", &e)
               & DIR_CACHE_NEGATIVE) {
        ret = 3;
    }

    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && (fake.ncommands != 3 || fake.commands[0] != afpCreateFile
                     || fake.commands[1] != afpOpenFork)) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief Whether a request of a command names a folder and a file
 *
 * @param[in] fake     the fake server, stopped
 * @param[in] command  FPCreateFile, FPOpenFork, FPSetFileDirParms or
 *                     FPGetFileDirParms
 * @param[in] nth      which of the command's requests, from 0
 * @param[in] did      the folder's directory ID
 * @param[in] name     the file's name
 * @returns 1 when that request carries did in bytes 4 to 7 and name as its
 *          path, by its length; 0 otherwise, and for a request not received
 */
static int request_names(const struct afp_fake_server *fake, uint8_t command,
                         unsigned int nth, uint32_t did, const char *name)
{
    /* The path follows the IDs, behind one word more in a set and two in
     * an open and a read. */
    const size_t at = command == afpCreateFile ? 8
                      : command == afpSetFileDirParms ? 10 : 12;
    const uint32_t wire = htonl(did);
    const uint16_t length = htons((uint16_t) strlen(name));
    unsigned int seen = 0;

    for (unsigned int i = 0; i < fake->ncommands && i < 64; i++) {
        const unsigned char *request = fake->requests[i];

        if (fake->commands[i] != command) {
            continue;
        }

        if (seen < nth) {
            seen++;
            continue;
        }

        /* A UTF-8 path: its type, a hint of four bytes, a length of two. */
        return memcmp(request + 4, &wire, sizeof(wire)) == 0
               && request[at] == kFPUTF8Name
               && memcmp(request + at + 5, &length, sizeof(length)) == 0
               && memcmp(request + at + 7, name, strlen(name)) == 0;
    }

    return 0;
}

/*!
 * @brief A create forgets the parameters of its folder, whose date and
 *        entries change, unless it finds a file there
 *
 * The create, its open, and the mode's set and its read each name the file
 * by that folder's ID.
 *
 * @param[in] how  1 for a name taken, 2 for a mount that denies a second
 *                 writer, 3 for a volume with UNIX privileges, 0 for none
 * @returns 0, or the number of the step that failed
 */
static int utest_create_forgets_its_folder(int how)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    unsigned int reads;
    uint32_t folder = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = how == 2 ? VOLUME_EXTRA_FLAGS_DENY_WRITE
                              : how == 3 ? VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX
                              : 0;
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.file_params = 1;
    fake.params_cnid = 1;
    fake.cnid_by_name = 1;
    fake.params_dirs = 1;
    fake.name_taken = how == 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    /* Netatalk keeps ids of -1, so its set goes without a read before it. */
    if (how == 3) {
        identify_as(&fake, "Netatalk4.2.3");
    }

    if (ml_getattr(&fake.volume, "/dir", &st) != 0 || !S_ISDIR(st.st_mode)) {
        ret = 2;
    } else if (ml_create(&fake.volume, "/dir/file", 0644, O_RDWR | O_CREAT,
                         &fp) != 0) {
        ret = 3;
    } else {
        folder = (uint32_t) st.st_ino;
        reads = afp_fake_server_count(&fake, afpGetFileDirParms);

        if (ml_getattr(&fake.volume, "/dir", &st) != 0
                || afp_fake_server_count(&fake, afpGetFileDirParms)
                != reads + (how != 1)) {
            ret = 4;
        }
    }

    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && (afp_fake_server_received(&fake, afpCreateFile) != 1
                     || afp_fake_server_received(&fake, afpOpenFork) != 1
                     || !request_names(&fake, afpCreateFile, 0, folder, "file")
                     || !request_names(&fake, afpOpenFork, 0, folder,
                                       "file"))) {
        ret = 5;
    }

    /* The first FPGetFileDirParms is the folder's stat, the second the read
     * sent with the set. */
    if (ret == 0 && how == 3
            && (!request_names(&fake, afpSetFileDirParms, 0, folder, "file")
                || !request_names(&fake, afpGetFileDirParms, 1, folder,
                                  "file"))) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A created file's fork is on the volume's list, counted as a writer
 *        while it is open
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_created_fork_is_listed(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int writers;
    int listed;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_create(&fake.volume, "/file", 0644, O_RDWR | O_CREAT, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    pthread_mutex_lock(&fake.volume.open_forks_mutex);
    listed = fake.volume.open_forks == fp;
    pthread_mutex_unlock(&fake.volume.open_forks_mutex);
    writers = __atomic_load_n(&fake.volume.writable_forks, __ATOMIC_RELAXED);
    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (!listed) {
        return 3;
    } else if (writers != 1) {
        return 4;
    }

    return __atomic_load_n(&fake.volume.writable_forks, __ATOMIC_RELAXED) == 0
           ? 0 : 5;
}

/*!
 * @brief An open a deny conflict refuses, or one left unanswered, leaves the
 *        file, with the mode asked for where its create made it
 *
 * Another client holds the file open, or the server may still open the fork;
 * either way the open goes once.
 *
 * @param[in] taken       whether the create finds a file at the name
 * @param[in] unanswered  1 for an open left unanswered, 0 for a deny conflict
 * @returns 0, or the number of the step that failed
 */
static int utest_failed_open_keeps_the_file(int taken, int unanswered)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.name_taken = taken ? 1 : 0;

    if (unanswered) {
        fake.hold = afpOpenFork;
        fake.hold_aside = 1;
    } else {
        fake.refuse = afpOpenFork;
        fake.refusal = kFPDenyConflict;
    }

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    fake.server->dsi_default_timeout = 1;
    rc = ml_create(&fake.volume, "/file", 0600, O_RDWR | O_CREAT, &fp);
    afp_fake_server_release(&fake);
    afp_fake_server_stop(&fake);

    if (rc != (unanswered ? -ETIMEDOUT : -EBUSY)) {
        return 2;
    }

    if (afp_fake_server_received(&fake, afpDelete) != 0) {
        return 3;
    }

    if (afp_fake_server_received(&fake, afpOpenFork) != 1) {
        return 4;
    }

    if (taken) {
        return afp_fake_server_received(&fake, afpSetFileDirParms) == 0
               ? 0 : 5;
    }

    return afp_fake_server_received(&fake, afpSetFileDirParms) == 1
           && fake.set_mode == 0600 ? 0 : 6;
}

/*!
 * @brief An open the replay cache has no place for beside its create goes
 *        once, behind the create's answer
 *
 * The thread's own FPZzzzz and the create fill the cache. Such an open that
 * finds no file does not go again.
 *
 * @param[in] missing  whether the open finds no file
 * @returns 0, or the number of the step that failed
 */
static int utest_full_replay_cache_keeps_the_open_out(int missing)
{
    struct afp_fake_server fake;
    struct other_apart own;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&own, 0, sizeof(own));
    fake.opens_missing = (uint8_t) missing;
    fake.hold = afpZzzzz;
    fake.hold_full = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->supports_replay_cache = 1;
    fake.server->replay_cache_size = 2;
    own.server = fake.server;
    own.result = 1;
    send_zzzzz_apart(&own);

    if (own.result != 0) {
        ret = 2;
    } else if (ml_create(&fake.volume, "/file", 0644, O_RDWR | O_CREAT, &fp)
               != (missing ? -ENOENT : 0)) {
        ret = 3;
    } else if (fake.server->stats.replay_cache_full != 1
               || afp_fake_server_count(&fake, afpOpenFork) != 1) {
        ret = 4;
    } else if (!missing && !fp->created) {
        ret = 5;
    }

    close_record(&fake.volume, fp);

    if (own.result == 0 && afpc_dsi_wait(fake.server, &own.request) != 0
            && ret == 0) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A create or a created mode the replay cache has no place for is
 *        sent waited for
 *
 * The thread's own FPZzzzz fills the cache. A create sent so is a soft one,
 * its open behind its answer; a set sent so goes without its read.
 *
 * @param[in] mode  0 for a create, 1 for a file's mode, 2 for a create while
 *                  the FPZzzzz stays unanswered, 3 for room for the set alone
 * @returns 0, or the number of the step that failed
 */
static int utest_full_replay_cache_sends_waited_for(int mode)
{
    struct afp_fake_server fake;
    struct other_apart own;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&own, 0, sizeof(own));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.hold = afpZzzzz;
    fake.hold_full = mode != 2;
    fake.hold_aside = mode == 2;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    fake.server->supports_replay_cache = 1;
    fake.server->replay_cache_size = mode == 3 ? 2 : 1;
    own.server = fake.server;
    own.result = 1;
    send_zzzzz_apart(&own);

    if (own.result != 0) {
        ret = 2;
    } else if (mode == 1 || mode == 3) {
        ml_set_created_mode(&fake.volume, "/file", 0600);
    } else if (ml_create(&fake.volume, "/file", 0600, O_RDWR | O_CREAT, &fp)
               != 0) {
        ret = 3;
    }

    close_record(&fake.volume, fp);

    /* After a create the set's read finds the cache full while the set, the
     * one request it holds, has no answer yet. */
    if (ret == 0 && (mode == 0 ? fake.server->stats.replay_cache_full < 1
                     : fake.server->stats.replay_cache_full
                     != (mode == 2 ? 2U : 1U))) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (own.result == 0 && afpc_dsi_wait(fake.server, &own.request) != 0
            && ret == 0) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);

    if (ret == 0
            && (afp_fake_server_received(&fake, afpCreateFile)
                != (mode == 0 || mode == 2)
                || afp_fake_server_received(&fake, afpSetFileDirParms) != 1
                || fake.set_mode != 0600)) {
        ret = 6;
    }

    if (ret == 0 && mode >= 1
            && (afp_fake_server_received(&fake, afpOpenFork) != (mode == 2)
                || afp_fake_server_received(&fake, afpGetFileDirParms) != 0)) {
        ret = 7;
    }

    /* The create sent waited for is a soft one, as the flight's is. */
    for (unsigned int i = 0; ret == 0 && i < fake.ncommands; i++) {
        if (fake.commands[i] == afpCreateFile
                && (fake.requests[i][1] & kFPHardCreate)) {
            ret = 8;
        }
    }

    return ret;
}

/*!
 * @brief An open that finds no file its create made fails, and neither a
 *        mode nor a removal follows it
 *
 * An open sent with its create goes again once; one behind the create's
 * answer, as on a thread that denies a second writer, does not.
 *
 * @param[in] behind  whether the open goes behind the create's answer
 * @returns 0, or the number of the step that failed
 */
static int utest_open_finding_no_file_fails(int behind)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.opens_missing = 2;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    ll_set_thread_deny_write(behind);
    rc = ml_create(&fake.volume, "/a", 0644, O_RDWR | O_CREAT, &fp);
    ll_set_thread_deny_write(0);
    afp_fake_server_stop(&fake);

    if (rc != -ENOENT) {
        return 2;
    }

    /* Nothing of this create's holds the name: no FPDelete goes. */
    if (afp_fake_server_received(&fake, afpOpenFork) != (behind ? 1U : 2U)
            || afp_fake_server_received(&fake, afpDelete) != 0) {
        return 3;
    }

    /* Nor does the mode, to whatever holds the name by then. */
    return afp_fake_server_received(&fake, afpSetFileDirParms) == 0 ? 0 : 4;
}

/*!
 * @brief A create that finds a file at the name opens it once, and gives it
 *        no mode
 *
 * The fork the flight's open opened is the descriptor's: no second open
 * goes, and one close.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_create_of_a_file_there_sets_no_mode(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.name_taken = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");

    if (ml_create(&fake.volume, "/file", 0600, O_RDWR | O_CREAT, &fp) != 0) {
        ret = 2;
    }

    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    /* The create, its open, and the close of that one fork: no set. */
    if (ret == 0 && (fake.ncommands != 3 || fake.commands[0] != afpCreateFile
                     || fake.commands[1] != afpOpenFork
                     || fake.commands[2] != afpCloseFork)) {
        ret = 3;
    }

    return ret;
}

/*!
 * @brief A created directory's mode goes without a read
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_created_directory_mode_has_no_read(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    rc = ml_mkdir(&fake.volume, "/dir", 0750);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return fake.ncommands == 2 && fake.commands[0] == afpCreateDir
           && fake.commands[1] == afpSetFileDirParms
           && fake.set_mode == 0750 ? 0 : 3;
}

/*!
 * @brief A create on an AFP 2 session sends its open only behind the
 *        create's answer
 *
 * Nothing follows a create the server refuses; the read of the fork's
 * length and the open follow one it answers.
 *
 * @param[in] refused  whether the server refuses the create
 * @returns 0, or the number of the step that failed
 */
static int utest_afp2_create_keeps_its_requests(int refused)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.refuse = refused ? afpCreateFile : 0;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->using_version = &afp22;
    rc = ml_create(&fake.volume, "/file", 0644, O_RDWR | O_CREAT, &fp);
    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (rc != (refused ? -EACCES : 0)) {
        return 2;
    }

    if (refused) {
        return fake.ncommands == 1 ? 0 : 3;
    }

    return fake.ncommands >= 3 && fake.commands[0] == afpCreateFile
           && fake.commands[1] == afpGetFileDirParms
           && fake.commands[2] == afpOpenFork ? 0 : 4;
}

/*!
 * @brief A create of a file's resource fork sends the open of that fork
 *        only behind the create's answer
 *
 * Nothing follows a create the server refuses, and the open of the
 * resource fork follows one it answers.
 *
 * @param[in] refused  whether the server refuses the create
 * @returns 0, or the number of the step that failed
 */
static int utest_resource_create_keeps_its_requests(int refused)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int i;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fake.refuse = refused ? afpCreateFile : 0;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/.AppleDouble/file", O_RDWR | O_CREAT, &fp);
    close_record(&fake.volume, fp);
    afp_fake_server_stop(&fake);

    if (rc != (refused ? -EACCES : 0)) {
        return 2;
    }

    for (i = 0; i < fake.ncommands && fake.commands[i] != afpCreateFile; i++);

    if (refused) {
        return i + 1 == fake.ncommands ? 0 : 3;
    }

    return i + 1 < fake.ncommands && fake.commands[i + 1] == afpOpenFork
           && fake.requests[i + 1][1] == AFP_FORKTYPE_RESOURCE ? 0 : 4;
}

/*!
 * @brief An exclusive create of a name taken ends the absence the cache
 *        holds of it
 *
 * The stat after asks the server, and finds the file.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_failed_create_ends_a_cached_absence(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.file_params = 1;
    fake.params_cnid = 1;
    fake.name_taken = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    lookup_found_no_file(&fake);

    if (ml_create(&fake.volume, "/file", 0644, O_RDWR | O_CREAT | O_EXCL,
                  &fp) != -EEXIST) {
        ret = 2;
    } else if (ml_getattr(&fake.volume, "/file", &st) != 0
               || afp_fake_server_count(&fake, afpGetFileDirParms) != 1) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A create whose open the server refuses fails, and closes and
 *        removes nothing
 *
 * The name holds a file and the open is refused, or the server refuses the
 * create and the open finds no file: the two requests are all it sends.
 *
 * @param[in] taken  1 for a name taken, 0 for a create refused
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_open_of_a_create_sends_no_more(int taken)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.name_taken = taken ? 1 : 0;
    fake.refuse = taken ? afpOpenFork : afpCreateFile;
    fake.opens_missing = !taken;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_create(&fake.volume, "/file", 0644, O_RDWR | O_CREAT, &fp);
    afp_fake_server_stop(&fake);

    if (rc != -EACCES) {
        return 2;
    }

    return fake.ncommands == 2
           && afp_fake_server_received(&fake, afpDelete) == 0 ? 0 : 3;
}

/*!
 * @brief An open that finds a folder where its create made a file sets no
 *        mode and removes nothing
 *
 * Another client put the folder there, which FPDelete would remove.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_of_a_folder_changes_nothing(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.refuse = afpOpenFork;
    fake.refusal = kFPObjectTypeErr;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    rc = ml_create(&fake.volume, "/file", 0644, O_RDWR | O_CREAT, &fp);
    afp_fake_server_stop(&fake);

    if (rc != -EISDIR) {
        return 2;
    }

    if (afp_fake_server_received(&fake, afpDelete) != 0) {
        return 3;
    }

    /* The folder keeps its mode. */
    return afp_fake_server_received(&fake, afpSetFileDirParms) == 0 ? 0 : 4;
}

/*!
 * @brief A create left unanswered closes the fork its open opened, and
 *        forgets the name
 *
 * The server answers the open and not the create: the fork closes unlisted,
 * and the name's absence goes, as the server may yet make the file.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unanswered_create_closes_its_open(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_dirent e;
    unsigned int absent;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake.hold = afpCreateFile;
    fake.hold_aside = 1;
    fake.inspect = afpCloseFork;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    identify_as(&fake, "Netatalk4.2.3");
    fake.server->dsi_default_timeout = 1;
    lookup_found_no_file(&fake);
    rc = ml_create(&fake.volume, "/file", 0600, O_RDWR | O_CREAT, &fp);
    absent = dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "file", &e)
             & DIR_CACHE_NEGATIVE;
    afp_fake_server_release(&fake);
    afp_fake_server_stop(&fake);

    if (rc != -EIO) {
        return 2;
    }

    if (absent) {
        return 3;
    }

    return fake.ncommands == 3 && fake.commands[2] == afpCloseFork
           && fake.forks_open == 0 && !fake.inspected
           && afp_fake_server_received(&fake, afpDelete) == 0
           && afp_fake_server_received(&fake, afpSetFileDirParms) == 0
           ? 0 : 4;
}

/*!
 * @brief A create holds the volume's open lock while its answers are out,
 *        and until its fork is listed
 *
 * Held to read, the lock keeps renames out and lets other opens through; the
 * create ends the name's absence before its fork waits for the list.
 *
 * @param[in] taken  whether a file holds the name
 * @returns 0, or the number of the step that failed
 */
static int utest_create_holds_the_open_lock(int taken)
{
    const struct timespec step = { 0, 5 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0644, .flags = O_RDWR | O_CREAT,
        .result = 1
    };
    struct afp_dirent e;
    pthread_t thread;
    int absent = 1;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.name_taken = taken ? 1 : 0;
    fake.hold = afpCreateFile;
    fake.hold_aside = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    lookup_found_no_file(&fake);

    if (!(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "file", &e)
            & DIR_CACHE_NEGATIVE)) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (pthread_create(&thread, NULL, create_file, &create) != 0) {
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (afp_fake_server_wait_held(&fake) != 0
            || !afp_fake_server_count_becomes(&fake, afpOpenFork, 1)) {
        ret = 4;
    } else if (pthread_rwlock_trywrlock(&fake.volume.open_lock) == 0) {
        pthread_rwlock_unlock(&fake.volume.open_lock);
        ret = 5;
    } else if (pthread_rwlock_tryrdlock(&fake.volume.open_lock) != 0) {
        /* Held to read: another open of the volume need not wait. */
        ret = 6;
    } else {
        pthread_rwlock_unlock(&fake.volume.open_lock);
    }

    pthread_mutex_lock(&fake.volume.open_forks_mutex);
    afp_fake_server_release(&fake);

    for (int waited = 0; absent && waited <= 2000; waited += 5) {
        absent = (dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "file", &e)
                  & DIR_CACHE_NEGATIVE) != 0;

        if (absent) {
            nanosleep(&step, NULL);
        }
    }

    if (ret == 0 && absent) {
        ret = 7;
    }

    /* The create's thread goes on to the list's mutex, which the case
     * holds: the lock stays held meanwhile. */
    for (int waited = 0; ret == 0 && waited < 250; waited += 5) {
        if (pthread_rwlock_trywrlock(&fake.volume.open_lock) == 0) {
            pthread_rwlock_unlock(&fake.volume.open_lock);
            ret = 8;
        } else {
            nanosleep(&step, NULL);
        }
    }

    pthread_mutex_unlock(&fake.volume.open_forks_mutex);
    pthread_join(thread, NULL);

    /* The create has let the lock go: a rename can take it. */
    if (ret == 0) {
        if (pthread_rwlock_trywrlock(&fake.volume.open_lock) != 0) {
            ret = 9;
        } else {
            pthread_rwlock_unlock(&fake.volume.open_lock);
        }
    }

    if (ret == 0 && create.result != 0) {
        ret = 10;
    }

    close_record(&fake.volume, create.fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A create that keeps its requests does not hold the volume's open
 *        lock while its answer is out
 *
 * On a mount that denies a second writer the create goes alone, and a rename
 * need not wait for its answer.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_kept_create_holds_no_lock(void)
{
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0644, .flags = O_RDWR | O_CREAT,
        .result = 1
    };
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_DENY_WRITE;
    fake.hold = afpCreateFile;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (pthread_create(&thread, NULL, create_file, &create) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else if (pthread_rwlock_trywrlock(&fake.volume.open_lock) != 0) {
        ret = 4;
    } else {
        pthread_rwlock_unlock(&fake.volume.open_lock);
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && create.result != 0) {
        ret = 5;
    }

    close_record(&fake.volume, create.fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A create that finds a file ends the absence a lookup stored while
 *        the create was out
 *
 * A lookup sent after the create, answered before another client made the
 * file, stores the absence; the stat after the create finds the file.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_found_file_ends_a_later_absence(void)
{
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0644, .flags = O_RDWR | O_CREAT,
        .result = 1
    };
    struct afp_dirent e;
    struct stat st;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.mapping = AFP_MAPPING_LOGINIDS;
    fake.file_params = 1;
    fake.params_cnid = 1;
    fake.name_taken = 1;
    fake.hold = afpCreateFile;
    fake.hold_aside = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    /* The cache's clock stands still: only the create ends the absence. */
    walk_now = 1000;
    fake.volume.cache.clock = walk_clock;

    if (pthread_create(&thread, NULL, create_file, &create) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    dir_cache_insert_negative(&fake.volume, AFP_ROOT_DID, "file",
                              dir_cache_changes(&fake.volume));

    if (ret == 0 && !(dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "file", &e)
                      & DIR_CACHE_NEGATIVE)) {
        ret = 4;
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && (create.result != 0
                     || ml_getattr(&fake.volume, "/file", &st) != 0)) {
        ret = 5;
    }

    close_record(&fake.volume, create.fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A create's open that a deny conflict refuses is tried again where
 *        the mount's own writer of the file was open before the create
 *
 * The writer's close is answered while the create's open is out: the open is
 * refused, and the second try opens the file.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_create_open_tries_again_after_a_writer(void)
{
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0644, .flags = O_RDWR | O_CREAT,
        .result = 1
    };
    struct afp_file_info *writer = NULL;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_DENY_WRITE;
    fake.name_taken = 1;
    fake.hold = afpOpenFork;
    fake.hold_aside = 1;
    fake.hold_skip = 1;
    fake.refuse = afpOpenFork;
    fake.refuse_skip = 1;
    fake.refusal = kFPDenyConflict;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/file", O_RDWR, &writer) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (pthread_create(&thread, NULL, create_file, &create) != 0) {
        ret = 3;
    } else {
        if (afp_fake_server_wait_held(&fake) != 0) {
            ret = 4;
        }

        close_record(&fake.volume, writer);
        writer = NULL;
        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);
    }

    close_record(&fake.volume, writer);

    if (ret == 0 && create.result != 0) {
        ret = 5;
    }

    close_record(&fake.volume, create.fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && afp_fake_server_received(&fake, afpOpenFork) != 3) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A create opened read-only on a mount that denies a second writer
 *        sends its open with it
 *
 * A read-only open denies no writer.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_only_create_on_a_deny_write_mount(void)
{
    struct afp_fake_server fake;
    struct create_call create = {
        .volume = &fake.volume, .mode = 0644, .flags = O_RDONLY | O_CREAT,
        .result = 1
    };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_DENY_WRITE;
    fake.hold = afpCreateFile;
    fake.hold_aside = 1;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (create_beside_held(&fake, &create, afpOpenFork) != 0) {
        ret = 2;
    } else if (create.result != 0) {
        ret = 3;
    }

    close_record(&fake.volume, create.fp);
    afp_fake_server_stop(&fake);

    /* The open asks to read, and denies nothing. */
    if (ret == 0
            && afp_fake_server_open_access(&fake) != AFP_OPENFORK_ALLOWREAD) {
        ret = 4;
    }

    return ret;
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
    TEST_int(utest_create_sends_its_open_with_it(), 0,
             "a create's open goes out before the create is answered, and "
             "nothing else with them");
    TEST_int(utest_created_file_is_not_truncated(), 0,
             "a file the create made is not truncated");
    TEST_int(utest_flight_open_asks_as_any_open(), 0,
             "the open sent with a create asks the server what an open sent "
             "alone asks");
    TEST_int(utest_pseudo_file_create_opens_it(), 0,
             "a create of an AppleDouble pseudo-file opens it and creates "
             "nothing");
    TEST_int(utest_create_of_the_server_icon_is_refused(), 0,
             "a create of the server icon is refused before any open");
    TEST_int(utest_stat_after_a_create(0, 0), 0,
             "the stat after a create on a volume without UNIX privileges "
             "asks the server");
    TEST_int(utest_stat_after_a_create(1, 0), 0,
             "the stat after a created mode takes the read sent with the set");
    TEST_int(utest_stat_after_a_create(1, 1), 0,
             "a created mode's read without a node ID is not stored");
    TEST_int(utest_stat_after_a_create(1, 2), 0,
             "a created mode's read that ends before its privileges is not "
             "stored");
    TEST_int(utest_read_before_the_set_keeps_no_record(), 0,
             "a read the server answers before the mode's set keeps no record");
    TEST_int(utest_refused_created_mode_keeps_no_record(), 0,
             "a created mode the server refuses is sent once, and its read "
             "keeps no record");
    TEST_int(utest_refused_mode_read_goes_once(), 0,
             "a created mode whose read the server refuses sends the set and "
             "the read once");
    TEST_int(utest_open_finding_no_file_goes_again(0), 0,
             "an open sent with its create that finds no file its create made "
             "goes again");
    TEST_int(utest_open_finding_no_file_goes_again(1), 0,
             "an open sent with its create that finds no file where its "
             "create found one goes again");
    TEST_int(utest_deny_write_create_keeps_its_requests(1), 0,
             "an exclusive create on a mount that denies a second writer "
             "opens nothing of a name taken, the name's absence ended");
    TEST_int(utest_deny_write_create_keeps_its_requests(0), 0,
             "a create on a mount that denies a second writer opens nothing "
             "of a name the server refuses, the name's absence ended");
    TEST_int(utest_deny_write_create_opens_its_file(), 0,
             "the open behind a create on a mount that denies a second "
             "writer opens the file, the name's absence ended");
    TEST_int(utest_create_forgets_its_folder(0), 0,
             "a create forgets the parameters of its folder");
    TEST_int(utest_create_forgets_its_folder(1), 0,
             "a create that finds a file keeps the parameters of its folder");
    TEST_int(utest_create_forgets_its_folder(2), 0,
             "a create on a mount that denies a second writer names the "
             "file's folder in its create and in its open");
    TEST_int(utest_create_forgets_its_folder(3), 0,
             "a created mode's set and the read sent with it name the file's "
             "folder");
    TEST_int(utest_created_fork_is_listed(), 0,
             "a created file's fork is on the volume's list, counted as a "
             "writer while it is open");
    TEST_int(utest_failed_open_keeps_the_file(0, 0), 0,
             "an open a deny conflict refuses leaves the file its create made, "
             "with the mode asked for");
    TEST_int(utest_failed_open_keeps_the_file(1, 0), 0,
             "an open a deny conflict refuses at a file its create found sets "
             "no mode and removes nothing");
    TEST_int(utest_full_replay_cache_keeps_the_open_out(0), 0,
             "an open the replay cache has no place for stays out of the "
             "flight and goes once");
    TEST_int(utest_full_replay_cache_sends_waited_for(3), 0,
             "a created mode's read the replay cache has no place for stays "
             "out, the set sent once");
    TEST_int(utest_full_replay_cache_sends_waited_for(0), 0,
             "a create the replay cache has no place for is sent waited for");
    TEST_int(utest_full_replay_cache_sends_waited_for(1), 0,
             "a created mode the replay cache has no place for is sent waited "
             "for");
    TEST_int(utest_full_replay_cache_sends_waited_for(2), 0,
             "a create and a mode the replay cache has no place for are sent "
             "waited for while its other request stays unanswered");
    TEST_int(utest_open_finding_no_file_fails(0), 0,
             "an open sent with its create that finds no file twice fails, "
             "with no mode set and nothing removed");
    TEST_int(utest_open_finding_no_file_fails(1), 0,
             "an open behind its create's answer that finds no file does not "
             "go again, with no mode set and nothing removed");
    TEST_int(utest_full_replay_cache_keeps_the_open_out(1), 0,
             "an open the replay cache kept from its create's flight that "
             "finds no file does not go again");
    TEST_int(utest_create_of_a_file_there_sets_no_mode(), 0,
             "a create that finds a file at the name opens it once and gives "
             "it no mode");
    TEST_int(utest_created_directory_mode_has_no_read(), 0,
             "a created directory's mode goes without a read");
    TEST_int(utest_afp2_create_keeps_its_requests(1), 0,
             "a create on an AFP 2 session sends its open only behind the "
             "create's answer");
    TEST_int(utest_afp2_create_keeps_its_requests(0), 0,
             "the open behind a create on an AFP 2 session follows the read "
             "of the fork's length");
    TEST_int(utest_resource_create_keeps_its_requests(1), 0,
             "a create of a resource fork sends the open of that fork only "
             "behind the create's answer");
    TEST_int(utest_resource_create_keeps_its_requests(0), 0,
             "the open behind a create of a resource fork opens that fork");
    TEST_int(utest_failed_open_keeps_the_file(0, 1), 0,
             "an open sent with its create that goes unanswered leaves the "
             "file, with the mode asked for");
    TEST_int(utest_failed_open_keeps_the_file(1, 1), 0,
             "an open that goes unanswered at a file its create found sets "
             "no mode and removes nothing");
    TEST_int(utest_failed_create_ends_a_cached_absence(), 0,
             "an exclusive create of a name taken ends the absence the cache "
             "holds of it");
    TEST_int(utest_refused_open_of_a_create_sends_no_more(1), 0,
             "a create whose open the server refuses at a name taken closes "
             "nothing and removes nothing");
    TEST_int(utest_refused_open_of_a_create_sends_no_more(0), 0,
             "a create the server refuses whose open finds no file closes "
             "nothing and removes nothing");
    TEST_int(utest_open_of_a_folder_changes_nothing(), 0,
             "an open that finds a folder where its create made a file sets "
             "no mode and removes nothing");
    TEST_int(utest_unanswered_create_closes_its_open(), 0,
             "a create left unanswered closes the fork its open opened and "
             "forgets the name");
    TEST_int(utest_create_holds_the_open_lock(0), 0,
             "a create holds the volume's open lock to read until its fork "
             "is listed, the name forgotten by then");
    TEST_int(utest_create_holds_the_open_lock(1), 0,
             "a create that finds a file holds the volume's open lock to read "
             "until its fork is listed, the name's absence ended by then");
    TEST_int(utest_refused_create_closes_under_the_open_lock(), 0,
             "a create the server refuses closes the fork its open opened "
             "before it lets go of the volume's open lock");
    TEST_int(utest_kept_create_holds_no_lock(), 0,
             "a create that keeps its requests does not hold the volume's "
             "open lock");
    TEST_int(utest_created_mode_forgets_the_other_names(1), 0,
             "a created mode's set forgets the file's parameters under "
             "another name");
    TEST_int(utest_created_mode_forgets_the_other_names(0), 0,
             "a created mode's read that is not kept forgets the file's "
             "parameters under another name");
    TEST_int(utest_overtaken_mode_read_is_not_stored(1), 0,
             "a created mode's read that a change at the name overtook is not "
             "stored");
    TEST_int(utest_overtaken_mode_read_is_not_stored(0), 0,
             "a created mode's read that a removal in its folder overtook "
             "leaves no record of the mode before the set");
    TEST_int(utest_overtaken_mode_read_is_not_stored(4), 0,
             "a created mode's read that a removal of the file's name in "
             "another folder overtook is not stored");
    TEST_int(utest_overtaken_mode_read_is_not_stored(2), 0,
             "a created mode's read that another reply overtook leaves no "
             "record of the mode before the set");
    TEST_int(utest_overtaken_mode_read_is_not_stored(3), 0,
             "a reply of the mode before the set that is stored after the "
             "set's read keeps no parameters");
    TEST_int(utest_found_file_ends_a_later_absence(), 0,
             "a create that finds a file ends the absence a lookup stored "
             "while the create was out");
    TEST_int(utest_create_open_tries_again_after_a_writer(), 0,
             "a create's open that a deny conflict refuses is tried again "
             "where the mount's writer was open before the create");
    TEST_int(utest_read_only_create_on_a_deny_write_mount(), 0,
             "a read-only create on a mount that denies a second writer "
             "sends its open with it");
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
    TEST_int(utest_cached_directory_is_not_asked_again(), 0,
             "a directory the cache still answers for is not asked again");
    TEST_int(utest_moved_directory_ends_the_lookups_together(), 0,
             "an answer that names another ID ends the lookups sent with it");
    TEST_int(utest_later_not_found_is_stored(0), 0,
             "a later lookup's \"not found\" is stored as an absence");
    TEST_int(utest_later_not_found_is_stored(1), 0,
             "a \"not found\" behind a folder dated later is stored as an "
             "absence");
    TEST_int(utest_unanswered_lookups_fail_after_one_wait(), 0,
             "lookups that go unanswered fail the walk after one wait");
    TEST_int(utest_refused_name_ends_the_lookups_before_it(), 0,
             "a name the volume refuses is asked after the directory before");
    TEST_int(utest_eight_lookups_go_together(8), 0,
             "eight lookups go together");
    TEST_int(utest_eight_lookups_go_together(9), 0,
             "a ninth lookup does not go with the eight");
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
    TEST_int(utest_lookup_without_a_place_is_asked_next(), 0,
             "a lookup the replay cache has no place for is asked for next");
    TEST_int(utest_walk_without_a_place_asks_for_the_rest_next(), 0,
             "a walk that finds no place for a lookup asks for the rest next");
    TEST_int(utest_first_lookup_without_a_place_goes_waited_for(), 0,
             "a walk's first lookup without a place in the replay cache goes "
             "waited for");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .held_after = 4, .held = 4, .counted = 2000,
        .requests = 14
    }), 0, "a large listing asks for its pages ahead from its third on");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .held_after = 3, .held = 3, .counted = 2000,
        .requests = 14
    }), 0, "a page goes out as a reply leaves it a place");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .held_after = 4, .held = 5, .counted = 2000
    }), 0, "a fifth page does not go while four wait after two taken");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 4000, .held_after = 8, .held = 8, .counted = 4000,
        .requests = 27
    }), 0, "eight pages wait once six are taken");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 8000, .held_after = 16, .held = 16, .counted = 8000,
        .requests = 54
    }), 0, "sixteen pages wait once fourteen are taken");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 8000, .held_after = 17, .held = 17, .counted = 8000
    }), 0, "a seventeenth page does not go while sixteen wait");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .held_after = 3, .held = 2, .counted = 2000,
        .room = 2, .requests = 14
    }), 0, "pages go out two at a time at a replay cache of two");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .held_after = 3, .held = 3, .counted = 2000,
        .room = 2
    }), 0, "a third page does not go while a replay cache of two is full");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .counted = 2000, .room = 1, .full = 1,
        .requests = 12
    }), 0, "a replay cache with one place lists a page at a time");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 700, .longer = 401, .counted = 700, .room = 1, .full = 1,
        .requests = 10
    }), 0, "a page not asked for behind a cut one starts no listing again");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 700, .longer = 401, .counted = 700, .requests = 11
    }), 0, "a page cut short ends the pages asked for ahead");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .unlisted = 10, .counted = 2400, .requests = 18
    }), 0, "a listing's end repeats no entry the server counts past");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 700, .longer = 401, .unlisted = 10, .counted = 701,
        .requests = 11
    }), 0, "a page after a cut one repeats no entry");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 700, .longer = 401, .twin = 600, .counted = 700,
        .requests = 11
    }), 0, "a second name of one object is listed after a cut page");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 700, .longer = 401, .same = 600, .counted = 700,
        .requests = 11
    }), 0, "a second object under one name is listed after a cut page");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 1140, .longer = 1101, .gone = 30, .counted = 1300,
        .requests = 16
    }), 0, "a listing whose place the server lost starts again");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 1140, .longer = 1101, .fat = 1116, .gone = 30,
        .counted = 1300, .requests = 16
    }), 0, "a page short of its room by an entry of 1,200 bytes was cut");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 1149, .gone = 30, .counted = 1300, .requests = 9
    }), 0, "a page with room for 1,500 bytes more is the directory's end");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .counted = 1000, .requests = 12
    }), 0, "a count the directory has outgrown ends the pages ahead");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .over = 30, .counted = 2000, .requests = 13
    }), 0, "a page of more entries than asked for ends the pages ahead");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .counted = 2000, .root = 1, .requests = 11
    }), 0, "a volume's root lists a page at a time");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 360, .counted = 360, .requests = 3
    }), 0, "a directory of two pages asks for no page ahead");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .requests = 11, .params = 1
    }), 0, "a server that gives no count lists a page at a time");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .held_after = 3, .held = 3, .asked = 2000,
        .beside = 1, .requests = 14, .params = 1
    }), 0, "a count the caller does not hold is asked for beside the first "
    "page");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .asked = 2000, .room = 1, .full = 1, .full_first = 1,
        .requests = 11
    }), 0, "a count without a place in the replay cache is not asked for");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .asked = 2000, .room = 1, .full = 1, .own = 1,
        .requests = 11
    }), 0, "a first page without a place in the replay cache goes without "
    "the count");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .asked = 2000, .root = 1, .requests = 11
    }), 0, "a volume's root asks for no count");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .asked = 2000, .afp30 = 1, .requests = 11
    }), 0, "a session of AFP 3.0 asks for no count");
    TEST_int(utest_listing_asks_for_a_count_the_cache_lost(), 0,
             "a listing after the client's change in its directory asks for "
             "the count again");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 2000, .counted = 2000, .afp30 = 1, .requests = 11
    }), 0, "a session of AFP 3.0 lists a page at a time");
    TEST_int(utest_listing_is_whole_in_the_requests_counted(
    &(struct listing_case) {
        .entries = 300, .counted = 2000, .requests = 3
    }), 0, "a second page that ends the directory asks for no page ahead");
    TEST_int(utest_overtaken_page_is_not_stored(), 0,
             "a page asked for ahead that a removal overtook stores no entry");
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
    return test_tap_finish();
}
