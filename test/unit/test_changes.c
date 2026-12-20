/*
 * test_changes.c: changes whose node IDs move as the kernel's inodes do
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of the hide pair, an unlink's hide, opens by node ID, a
 *        server copy and a swap, on the fake server's table of objects
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/did.h"
#include "lib/forklist.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "lib/resource.h"
#include "lib/xattr.h"
#include "path_forms.h"
#include "points.h"
#include "tap.h"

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

static char logged[8192];
static pthread_mutex_t logged_lock = PTHREAD_MUTEX_INITIALIZER;

/*!
 * @brief Keep a log message at INFO or above, and swallow every other
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  the message's level
 * @param[in] message   the message
 */
static void keep_log(void *priv, enum logtypes logtype, int loglevel,
                     const char *message)
{
    (void) priv;
    (void) logtype;

    if (loglevel > LOG_INFO) {
        return;
    }

    pthread_mutex_lock(&logged_lock);
    size_t used = strlen(logged);
    snprintf(logged + used, sizeof(logged) - used, "%s\n", message);
    pthread_mutex_unlock(&logged_lock);
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = keep_log,
};

/*!
 * @brief Show the kept log lines as TAP diagnostics, then forget them
 */
static void show_log(void)
{
    char *next;
    pthread_mutex_lock(&logged_lock);

    /* A full buffer cuts its last line before the newline. */
    for (char *line = logged; *line; line = next) {
        next = line + strcspn(line, "\n");

        if (*next) {
            *next++ = '\0';
        }

        printf("# log: %s\n", line);
    }

    logged[0] = '\0';
    pthread_mutex_unlock(&logged_lock);
}

/*!
 * @brief Forget the kept log lines
 */
static void forget_log(void)
{
    pthread_mutex_lock(&logged_lock);
    logged[0] = '\0';
    pthread_mutex_unlock(&logged_lock);
}

/*!
 * @brief Put an object in the fake server's table
 *
 * @param[in,out] fake   the fake server, not started or under its lock
 * @param[in]     i      its entry
 * @param[in]     name   its name in the root
 * @param[in]     cnid   its node ID
 * @param[in]     isdir  1 for a folder
 */
static void put_object(struct afp_fake_server *fake, unsigned int i,
                       const char *name, uint32_t cnid, uint8_t isdir)
{
    fake->objects[i].did = AFP_ROOT_DID;
    snprintf(fake->objects[i].name, sizeof(fake->objects[i].name), "%s",
             name);
    fake->objects[i].cnid = cnid;
    fake->objects[i].isdir = isdir;
}

/*!
 * @brief Start the table's server as Netatalk, which runs requests in order
 *
 * @param[in,out] fake  the fake server, zeroed with its objects and knobs set
 * @returns 0, or -1 when the server cannot start
 */
static int change_start(struct afp_fake_server *fake)
{
    fake->file_params = 1;
    fake->table = 1;

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    fake->server->server_type = AFPC_SERVER_TYPE_NETATALK;
    /* As afpd's volumes: a request names an object in UTF-8. */
    fake->volume.attributes |= kSupportsUTF8Names | kSupportsFileIDs;
    fake->volume.mapping = AFP_MAPPING_COMMON;
    fake->volume.cache.clock = case_clock;
    fake->volume.cache.wall = case_clock;
    return 0;
}

/*!
 * @brief The node ID at a name of the stopped server's table
 *
 * @param[in] fake  the fake server, stopped
 * @param[in] name  the name in the root
 * @returns the node ID, or 0 for no object there
 */
static uint32_t cnid_at(struct afp_fake_server *fake, const char *name)
{
    const struct afp_fake_object *o =
        afp_fake_server_object(fake, AFP_ROOT_DID, name);
    return o ? o->cnid : 0;
}

/*!
 * @brief How many hidden names the server's table holds
 *
 * @param[in] fake  the fake server, stopped or under its lock
 * @returns the hidden files
 */
static unsigned int hidden_left(const struct afp_fake_server *fake)
{
    unsigned int n = 0;

    for (unsigned int i = 0; i < AFP_FAKE_SERVER_OBJECTS; i++) {
        n += fake->objects[i].did != 0
             && strncmp(fake->objects[i].name, ".fuse_hidden", 12) == 0;
    }

    return n;
}

/*!
 * @brief Put a record of an object in the root into the volume's cache
 *
 * @param[in,out] volume      the volume
 * @param[in]     name        its name
 * @param[in]     cnid        its node ID
 * @param[in]     isdir       1 for a folder
 * @param[in]     attributes  its attributes
 */
static void cache_object(struct afp_volume *volume, const char *name,
                         uint32_t cnid, uint8_t isdir, uint16_t attributes)
{
    struct afp_dirent e;
    memset(&e, 0, sizeof(e));
    e.cnid = cnid;
    e.isdir = isdir;
    e.attributes = attributes;
    e.valid = kFPNodeIDBit | kFPAttributeBit | kFPParentDirIDBit
              | kFPModDateBit;
    e.parent_did = AFP_ROOT_DID;
    dir_cache_upsert(volume, AFP_ROOT_DID, name, &e,
                     dir_cache_changes(volume));
}

/*!
 * @brief The place of a command's request among the stopped server's requests
 *
 * @param[in] fake     the fake server, stopped
 * @param[in] command  the AFP command
 * @param[in] nth      which of its requests, from 0
 * @returns the place, or UINT_MAX for none
 */
static unsigned int place_of(const struct afp_fake_server *fake,
                             uint8_t command, unsigned int nth)
{
    for (unsigned int i = 0; i < fake->ncommands && i < 64; i++) {
        if (fake->commands[i] == command && nth-- == 0) {
            return i;
        }
    }

    return UINT_MAX;
}

/*!
 * @brief Start a server whose cached file a (40) is at b, file 41 at a
 *
 * @param[in,out] fake  the fake server, zeroed with its knobs set
 * @returns 0, or -1 when the server cannot start
 */
static int replaced_start(struct afp_fake_server *fake)
{
    put_object(fake, 0, "a", 40, 0);
    /* Contents, so that the files' forks are not empty */
    fake->objects[0].data = 1;

    if (change_start(fake) != 0) {
        return -1;
    }

    cache_object(&fake->volume, "a", 40, 0, 0);
    pthread_mutex_lock(&fake->lock);
    snprintf(fake->objects[0].name, sizeof(fake->objects[0].name), "b");
    put_object(fake, 1, "a", 41, 0);
    fake->objects[1].data = 2;
    pthread_mutex_unlock(&fake->lock);
    return 0;
}

/*!
 * @brief Whether a change by node ID reached the file at its new name alone
 *
 * @param[in] fake     the fake server, stopped
 * @param[in] command  the change's command
 * @returns 1 when it did, else 0
 */
static int changed_after_the_fallbacks_open(const struct afp_fake_server *fake,
                                            uint8_t command)
{
    const unsigned int change = place_of(fake, command, 0);
    unsigned int fallback = UINT_MAX;
    unsigned int open = UINT_MAX;

    for (unsigned int i = 0; fallback == UINT_MAX && i < fake->ncommands
            && i < 64; i++) {
        uint32_t did;
        memcpy(&did, fake->requests[i] + 4, sizeof(did));

        if (fake->commands[i] == afpGetFileDirParms && ntohl(did) == 40) {
            fallback = i;
        }
    }

    for (unsigned int n = 0; fallback != UINT_MAX; n++) {
        open = place_of(fake, afpOpenFork, n);

        if (open >= fallback) {
            break;
        }
    }

    return change != UINT_MAX && open != UINT_MAX && open > fallback
           && change > open;
}

/*!
 * @brief An O_TRUNC open of node 40 truncates it at b, not the new file at a
 *
 * @param[in] afp2     1 for AFP 2.2, whose open reads the name's node ID first
 * @param[in] refusal  0, or the refusal of a read by the number, as Netatalk
 *                     3.1's kFPObjectTypeErr, after which FPResolveID finds it
 * @returns 0, or the number of the step that failed
 */
static int utest_truncating_open_by_node_meets_another_file(int afp2,
                                                            int32_t refusal)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.file_number_refusal = refusal;

    if (replaced_start(&fake) != 0) {
        return 1;
    }

    if (afp2) {
        fake.server->using_version = &afp22;
    }

    rc = ml_open_node(&fake.volume, 40, 0, O_WRONLY | O_TRUNC, &fp);

    if (rc == 0) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    if (!changed_after_the_fallbacks_open(&fake, afpSetForkParms)) {
        return 3;
    }

    return (place_of(&fake, afpResolveID, 0) != UINT_MAX) == (refusal != 0)
           ? 0 : 4;
}

/*!
 * @brief A truncate of node 40 truncates it at b, not the new file at a
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_truncate_by_node_meets_another_file(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));

    if (replaced_start(&fake) != 0) {
        return 1;
    }

    rc = ml_truncate_node(&fake.volume, 40, 0, 0);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return changed_after_the_fallbacks_open(&fake, afpSetForkParms) ? 0 : 3;
}

/*!
 * @brief A removal of node 40's resource fork empties it at b, not at a
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_resource_fork_by_node_meets_another_file(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.resource_length = 10;

    if (replaced_start(&fake) != 0) {
        return 1;
    }

    rc = ml_removexattr_node(&fake.volume, 40, AFP_XATTR_RESOURCEFORK);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        printf("# the removal answered %d\n", rc);
        return 2;
    }

    return changed_after_the_fallbacks_open(&fake, afpSetForkParms) ? 0 : 3;
}

/*!
 * @brief A removal of node 40's resource fork empties it at b, where the
 *        new file at a has empty forks
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_resource_fork_by_node_meets_an_empty_file(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.resource_length = 10;

    if (replaced_start(&fake) != 0) {
        return 1;
    }

    pthread_mutex_lock(&fake.lock);
    fake.objects[1].data = 0;
    pthread_mutex_unlock(&fake.lock);
    rc = ml_removexattr_node(&fake.volume, 40, AFP_XATTR_RESOURCEFORK);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        printf("# the removal answered %d\n", rc);
        return 2;
    }

    return changed_after_the_fallbacks_open(&fake, afpSetForkParms) ? 0 : 3;
}

/*!
 * @brief A resource open by node ID goes by its lapsed record, no read first
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_resource_open_by_node_takes_a_lapsed_record(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int reads;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.resource_length = 10;
    put_object(&fake, 0, "a", 40, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 40, 0, 0);
    case_now += DIR_CACHE_DID_TTL + 1;
    reads = afp_fake_server_count(&fake, afpGetFileDirParms);
    rc = ml_open_node(&fake.volume, 40, AFP_META_RESOURCE, O_RDONLY, &fp);
    reads = afp_fake_server_count(&fake, afpGetFileDirParms) - reads;

    if (rc == 0) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0) {
        printf("# the open answered %d\n", rc);
        return 2;
    }

    if (reads != 0) {
        printf("# %u FPGetFileDirParms before the open\n", reads);
        return 3;
    }

    return 0;
}

/*!
 * @brief A record by a folder's own ID answers its parent from the cache
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_parent_of_a_folder_by_its_own_id(void)
{
    struct afp_fake_server fake;
    struct afp_dirent e;
    uint32_t parent = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "x", 50, 1);

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "x", 50, 1, 0);
    case_now += DIR_CACHE_DID_TTL + 1;
    /* The record a reply by the folder's own ID stores */
    memset(&e, 0, sizeof(e));
    e.cnid = 50;
    e.isdir = 1;
    e.parent_did = AFP_ROOT_DID;
    e.valid = kFPNodeIDBit | kFPParentDirIDBit | kFPModDateBit;
    dir_cache_upsert(&fake.volume, 50, "", &e,
                     dir_cache_changes(&fake.volume));
    rc = ml_parent_node(&fake.volume, 50, &parent);
    afp_fake_server_stop(&fake);

    if (rc != 0 || parent != AFP_ROOT_DID) {
        printf("# the parent answered %d, %u\n", rc, parent);
        return 2;
    }

    return fake.ncommands == 0 ? 0 : 3;
}

/*!
 * @brief A reply by a folder's own ID does not extend its name's identity
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reply_by_own_id_keeps_the_names_life(void)
{
    char name[AFPC_MAX_NAME_BYTES];
    struct afp_fake_server fake;
    struct afp_dirent e;
    unsigned int parent;
    unsigned int found;
    memset(&fake, 0, sizeof(fake));

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "x", 50, 1, 0);
    case_now += DIR_CACHE_DID_TTL - 20;
    memset(&e, 0, sizeof(e));
    e.cnid = 50;
    e.isdir = 1;
    e.parent_did = AFP_ROOT_DID;
    e.valid = kFPNodeIDBit | kFPParentDirIDBit | kFPModDateBit;
    dir_cache_upsert(&fake.volume, 50, "", &e,
                     dir_cache_changes(&fake.volume));
    case_now += 30;
    memset(&e, 0, sizeof(e));
    found = dir_cache_find_node(&fake.volume, 50, &parent, name, sizeof(name),
                                &e);
    afp_fake_server_stop(&fake);
    return found & DIR_CACHE_DID ? 2 : 0;
}

/*!
 * @brief On a volume that folds case, a rename to another case is one move
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_rename_to_another_case(void)
{
    for (uint8_t dir = 0; dir < 2; dir++) {
        struct afp_fake_server fake;
        const struct afp_fake_object *o;
        int rc;
        memset(&fake, 0, sizeof(fake));
        fake.table_folds_case = 1;
        put_object(&fake, 0, "Name", 70, dir);

        if (change_start(&fake) != 0) {
            return 1;
        }

        rc = dir ? rename_flags_path(&fake.volume, "/Name", "/name",
                                     ML_RENAME_REPLACE)
             : ml_rename(&fake.volume, "/Name", "/name");
        afp_fake_server_stop(&fake);
        o = afp_fake_server_object(&fake, AFP_ROOT_DID, "name");

        if (rc != 0 || !o || o->cnid != 70 || strcmp(o->name, "name") != 0
                || afp_fake_server_received(&fake, afpDelete) != 0
                || afp_fake_server_received(&fake, afpMoveAndRename) != 1) {
            printf("# %s: answer %d, moves %u, deletes %u\n",
                   dir ? "folder" : "file", rc,
                   afp_fake_server_received(&fake, afpMoveAndRename),
                   afp_fake_server_received(&fake, afpDelete));
            return 2;
        }
    }

    return 0;
}

/*!
 * @brief On a volume that folds case, an unlink forgets every spelling's record
 *
 * @param[in] both  1 where the cache holds both spellings' records, 0 for
 *                  the other spelling's alone, which the unlink reads
 * @returns 0, or the number of the step that failed
 */
static int utest_unlink_forgets_the_other_spelling(int both)
{
    struct afp_fake_server fake;
    struct ml_target t = { AFP_ROOT_DID, "g", "g" };
    struct ml_tail tail;
    struct afp_dirent e;
    int cached;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.table_folds_case = 1;
    put_object(&fake, 0, "g", 70, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (both) {
        cache_object(&fake.volume, "g", 70, 0, 0);
    }

    cache_object(&fake.volume, "G", 70, 0, 0);
    rc = ml_unlink_at(&fake.volume, &t, &tail);
    ml_tail_run(&tail);
    /* The stop below frees the cache. */
    cached = dir_cache_lookup(&fake.volume, AFP_ROOT_DID, "G", &e)
             & DIR_CACHE_DID;
    afp_fake_server_stop(&fake);

    if (rc != 0 || afp_fake_server_object(&fake, AFP_ROOT_DID, "g")) {
        return 2;
    }

    return cached ? 3 : 0;
}

/*!
 * @brief On an Apple server, a read flushes another spelling's written fork
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_flushes_the_other_spellings_fork(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *writer = NULL;
    struct afp_file_info *reader = NULL;
    char data[16] = "abc";
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.table_folds_case = 1;
    put_object(&fake, 0, "g", 70, 0);
    fake.objects[0].data = 1;
    fake.data_length = 4096;
    fake.read_file = 1;

    if (change_start(&fake) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;
    fake.server->quantum = 32768;

    if (ml_open(&fake.volume, "/g", O_RDWR, &writer) != 0
            || ml_write(&fake.volume, data, 3, 0, 0, writer) != 3
            || ml_open(&fake.volume, "/G", O_RDONLY, &reader) != 0
            || ml_read(&fake.volume, data, sizeof(data), 0, reader, &eof) < 0) {
        ret = 2;
    }

    for (unsigned int i = 0; i < 2; i++) {
        struct afp_file_info *fp = i == 0 ? reader : writer;

        if (fp) {
            ml_close(&fake.volume, fp);
            fork_record_put(fp);
        }
    }

    afp_fake_server_stop(&fake);
    return ret == 0 && afp_fake_server_received(&fake, afpFlushFork) == 0 ? 3
           : ret;
}

/*!
 * @brief A rename over a closed file sends the hide pair, its reads, the delete
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_rename_over_a_closed_file(void)
{
    struct afp_fake_server fake;
    int cached;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    cache_object(&fake.volume, "b", 61, 0, 0);
    rc = ml_rename(&fake.volume, "/a", "/b");
    /* The stop below frees the cache. */
    cached = dir_cache_node_id(&fake.volume, AFP_ROOT_DID, "b") == 60
             && dir_cache_node_id(&fake.volume, AFP_ROOT_DID, "a") == 0;
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    if (fake.ncommands != 5 || fake.commands[0] != afpMoveAndRename
            || fake.commands[1] != afpMoveAndRename
            || fake.commands[2] != afpGetFileDirParms
            || fake.commands[3] != afpGetFileDirParms
            || fake.commands[4] != afpDelete) {
        return 3;
    }

    if (cnid_at(&fake, "b") != 60 || cnid_at(&fake, "a") != 0
            || hidden_left(&fake) != 0) {
        return 4;
    }

    return cached ? 0 : 5;
}

/*!
 * @brief A rename over an open file leaves it hidden until its fork's close
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_rename_over_an_open_file(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int deletes;
    int marked = 0;
    int left;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);

    if (ml_open(&fake.volume, "/b", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    rc = ml_rename(&fake.volume, "/a", "/b");
    deletes = afp_fake_server_count(&fake, afpDelete);
    pthread_mutex_lock(&fake.volume.open_forks_mutex);
    marked = fp->hidden_did == AFP_ROOT_DID
             && strncmp(fp->name, ".fuse_hidden", 12) == 0
             && strcmp(fp->name, fp->hidden_name) == 0;
    pthread_mutex_unlock(&fake.volume.open_forks_mutex);
    pthread_mutex_lock(&fake.lock);
    left = 0;

    for (unsigned int i = 0; i < AFP_FAKE_SERVER_OBJECTS; i++) {
        left += fake.objects[i].did != 0 && fake.objects[i].cnid == 61
                && strcmp(fake.objects[i].name, fp->hidden_name) == 0;
    }

    pthread_mutex_unlock(&fake.lock);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (rc != 0 || deletes != 0) {
        return 3;
    }

    if (!marked || left != 1) {
        return 4;
    }

    return cnid_at(&fake, "b") == 60 && hidden_left(&fake) == 0
           && afp_fake_server_received(&fake, afpDelete) == 1 ? 0 : 5;
}

/*!
 * @brief A rename whose hidden file's delete is refused, as by another
 *        session's deny mode, answers 0 and leaves the hidden file, logged
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_hidden_delete_leaves_the_hidden_file(void)
{
    struct afp_fake_server fake;
    char refusal[64];
    int logged_it;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 0);
    fake.refusals[0].command = afpDelete;
    fake.refusals[0].nth = 0;
    fake.refusals[0].code = kFPFileBusy;
    snprintf(refusal, sizeof(refusal),
             "left on the server: its delete answered %d", kFPFileBusy);
    forget_log();

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    cache_object(&fake.volume, "b", 61, 0, 0);
    rc = ml_rename(&fake.volume, "/a", "/b");
    afp_fake_server_stop(&fake);
    pthread_mutex_lock(&logged_lock);
    logged_it = strstr(logged, refusal) != NULL;
    pthread_mutex_unlock(&logged_lock);

    if (rc != 0 || !logged_it) {
        return 2;
    }

    return cnid_at(&fake, "b") == 60 && cnid_at(&fake, "a") == 0
           && hidden_left(&fake) == 1
           && afp_fake_server_received(&fake, afpDelete) == 1 ? 0 : 3;
}

/*!
 * @brief A taken hidden name takes the next; ten answer EBUSY, deleting nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_hide_takes_the_next_hidden_name(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 0);
    /* The pair's two moves both meet the taken name. */
    fake.refusals[0].command = afpMoveAndRename;
    fake.refusals[0].nth = 0;
    fake.refusals[0].code = kFPObjectExists;
    fake.refusals[1].command = afpMoveAndRename;
    fake.refusals[1].nth = 1;
    fake.refusals[1].code = kFPObjectExists;

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    cache_object(&fake.volume, "b", 61, 0, 0);
    rc = ml_rename(&fake.volume, "/a", "/b");
    afp_fake_server_stop(&fake);

    if (rc != 0 || afp_fake_server_received(&fake, afpMoveAndRename) != 4
            || cnid_at(&fake, "b") != 60 || hidden_left(&fake) != 0) {
        return 2;
    }

    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 0);
    fake.refuse = afpMoveAndRename;
    fake.refusal = kFPObjectExists;

    if (change_start(&fake) != 0) {
        return 3;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    cache_object(&fake.volume, "b", 61, 0, 0);
    rc = ml_rename(&fake.volume, "/a", "/b");
    afp_fake_server_stop(&fake);

    if (rc != -EBUSY) {
        return 4;
    }

    return afp_fake_server_received(&fake, afpMoveAndRename) == 20
           && afp_fake_server_received(&fake, afpDelete) == 0
           && cnid_at(&fake, "b") == 61 ? 0 : 5;
}

/*!
 * @brief A hide that took a folder moves both back, the source first: EISDIR
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_hidden_name_holding_a_folder_moves_back(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 1);

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    cache_object(&fake.volume, "b", 64, 0, 0);
    rc = ml_rename(&fake.volume, "/a", "/b");
    afp_fake_server_stop(&fake);

    if (rc != -EISDIR) {
        return 2;
    }

    if (afp_fake_server_received(&fake, afpMoveAndRename) != 4
            || afp_fake_server_received(&fake, afpDelete) != 0) {
        return 3;
    }

    return cnid_at(&fake, "a") == 60 && cnid_at(&fake, "b") == 61
           && hidden_left(&fake) == 0 ? 0 : 4;
}

/*!
 * @brief A move refused after the hide moves the hidden file back and
 *        answers its error, the destination's fork unmarked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_move_moves_the_hidden_file_back(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int unmarked;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 0);
    /* A rename-inhibited source, which afpd tests at the move */
    fake.refusals[0].command = afpMoveAndRename;
    fake.refusals[0].nth = 1;
    fake.refusals[0].code = kFPObjectLocked;

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);

    if (ml_open(&fake.volume, "/b", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    rc = ml_rename(&fake.volume, "/a", "/b");
    pthread_mutex_lock(&fake.volume.open_forks_mutex);
    unmarked = fp->hidden_did == 0 && strcmp(fp->name, "b") == 0;
    pthread_mutex_unlock(&fake.volume.open_forks_mutex);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (rc != -EACCES || !unmarked) {
        return 3;
    }

    return cnid_at(&fake, "a") == 60 && cnid_at(&fake, "b") == 61
           && hidden_left(&fake) == 0
           && afp_fake_server_received(&fake, afpDelete) == 0 ? 0 : 4;
}

/*!
 * @brief A destination cached as inhibiting its delete or rename sends nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_inhibited_destination_sends_nothing(void)
{
    static const uint16_t inhibits[2] = {
        kFPDeleteInhibitBit, kFPRenameInhibitBit
    };
    static const int answers[2] = { -EPERM, -EACCES };

    for (int i = 0; i < 2; i++) {
        struct afp_fake_server fake;
        int rc;
        memset(&fake, 0, sizeof(fake));
        put_object(&fake, 0, "a", 60, 0);
        put_object(&fake, 1, "b", 61, 0);

        if (change_start(&fake) != 0) {
            return 1;
        }

        cache_object(&fake.volume, "a", 60, 0, 0);
        cache_object(&fake.volume, "b", 61, 0, inhibits[i]);
        rc = ml_rename(&fake.volume, "/a", "/b");
        afp_fake_server_stop(&fake);

        if (rc != answers[i] || fake.ncommands != 0) {
            return 2 + i;
        }
    }

    return 0;
}

/*!
 * @brief A folder cached as a file renamed over a file keeps both, with ENOTDIR
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_folder_cached_as_a_file_renamed_over_a_file(void)
{
    struct afp_fake_server fake;
    struct ml_target from = { AFP_ROOT_DID, "a", "a" };
    struct ml_target to = { AFP_ROOT_DID, "b", "b" };
    struct ml_tail tail;
    const struct afp_fake_object *a;
    const struct afp_fake_object *b;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 62, 1);
    put_object(&fake, 1, "b", 61, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    cache_object(&fake.volume, "b", 61, 0, 0);
    rc = ml_rename_flags_at(&fake.volume, &from, &to, ML_RENAME_REPLACE,
                            &tail);
    ml_tail_run(&tail);
    afp_fake_server_stop(&fake);

    if (rc != -ENOTDIR) {
        return 2;
    }

    a = afp_fake_server_object(&fake, AFP_ROOT_DID, "a");
    b = afp_fake_server_object(&fake, AFP_ROOT_DID, "b");

    if (a == NULL || !a->isdir || a->cnid != 62 || b == NULL || b->isdir
            || b->cnid != 61) {
        return 3;
    }

    return hidden_left(&fake) == 0
           && afp_fake_server_received(&fake, afpDelete) == 0 ? 0 : 4;
}

/*!
 * @brief A folder replace refused at its move or its delete keeps both folders
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_folder_replace_keeps_both(void)
{
    static const char *const cases[3] = { "inhibited", "entries", "locked" };
    static const int answers[3] = { -EACCES, -ENOTEMPTY, -EPERM };
    struct ml_target from = { AFP_ROOT_DID, "a", "a" };
    struct ml_target to = { AFP_ROOT_DID, "b", "b" };

    for (int i = 0; i < 3; i++) {
        struct afp_fake_server fake;
        const struct afp_fake_object *b;
        struct ml_tail tail;
        int rc;
        memset(&fake, 0, sizeof(fake));
        put_object(&fake, 0, "a", 60, 1);
        put_object(&fake, 1, "b", 61, 1);

        if (i == 0) {
            fake.objects[0].attributes = kFPRenameInhibitBit;
        } else {
            fake.refusals[0].command = afpDelete;
            fake.refusals[0].nth = 0;
            fake.refusals[0].code = i == 1 ? kFPDirNotEmpty : kFPObjectLocked;
        }

        if (change_start(&fake) != 0) {
            return 1;
        }

        rc = ml_rename_flags_at(&fake.volume, &from, &to, ML_RENAME_REPLACE,
                                &tail);
        ml_tail_run(&tail);
        afp_fake_server_stop(&fake);
        b = afp_fake_server_object(&fake, AFP_ROOT_DID, "b");

        if (rc != answers[i] || b == NULL || !b->isdir || b->cnid != 61
                || cnid_at(&fake, "a") != 60 || hidden_left(&fake) != 0) {
            printf("# %s: answer %d, b %u\n", cases[i], rc, b ? b->cnid : 0U);
            return 2 + i;
        }
    }

    return 0;
}

/*!
 * @brief A folder renamed onto its own parent answers ENOTEMPTY, nothing sent
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_folder_onto_its_parent_is_not_empty(void)
{
    struct afp_fake_server fake;
    struct ml_target from = { 60, "b", "b" };
    struct ml_target to = { AFP_ROOT_DID, "a", "a" };
    const struct afp_fake_object *b;
    struct ml_tail tail;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 1);
    put_object(&fake, 1, "b", 61, 1);
    fake.objects[1].did = 60;

    if (change_start(&fake) != 0) {
        return 1;
    }

    rc = ml_rename_flags_at(&fake.volume, &from, &to, ML_RENAME_REPLACE,
                            &tail);
    ml_tail_run(&tail);
    afp_fake_server_stop(&fake);
    b = afp_fake_server_object(&fake, 60, "b");

    if (rc != -ENOTEMPTY || cnid_at(&fake, "a") != 60 || !b || b->cnid != 61) {
        printf("# answer %d, a %u\n", rc, cnid_at(&fake, "a"));
        return 2;
    }

    return afp_fake_server_received(&fake, afpMoveAndRename) == 0
           && afp_fake_server_received(&fake, afpDelete) == 0 ? 0 : 3;
}

/*!
 * @brief An unlink of an open file hides it until the fork's close deletes it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlink_of_an_open_file_hides_it(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct ml_target t = { AFP_ROOT_DID, "f", "f" };
    struct ml_tail tail;
    unsigned int deletes;
    int marked;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    rc = ml_unlink_at(&fake.volume, &t, &tail);
    ml_tail_run(&tail);
    deletes = afp_fake_server_count(&fake, afpDelete);
    pthread_mutex_lock(&fake.volume.open_forks_mutex);
    /* The volume counts the mark, which a getattr tests first. */
    marked = fp->hidden_did == AFP_ROOT_DID
             && fake.volume.hidden_forks == 1;
    pthread_mutex_unlock(&fake.volume.open_forks_mutex);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    marked = marked && fake.volume.hidden_forks == 0;
    afp_fake_server_stop(&fake);

    if (rc != 0 || deletes != 0 || !marked) {
        return 3;
    }

    return cnid_at(&fake, "f") == 0 && hidden_left(&fake) == 0
           && afp_fake_server_received(&fake, afpDelete) == 1 ? 0 : 4;
}

/*!
 * @brief Whether a command's first request carried the name as a UTF-8 path
 *
 * @param[in] fake     the fake server, stopped
 * @param[in] command  the AFP command
 * @param[in] at       the offset of the request's first path
 * @param[in] name     the name
 * @returns 1 where it did, else 0
 */
static int first_named(const struct afp_fake_server *fake, uint8_t command,
                       size_t at, const char *name)
{
    const size_t n = strlen(name);

    for (unsigned int i = 0; i < fake->ncommands && i < 64; i++) {
        const unsigned char *r = fake->requests[i];

        if (fake->commands[i] == command) {
            return r[at] == 3 && ((size_t) r[at + 5] << 8 | r[at + 6]) == n
                   && memcmp(r + at + 7, name, n) == 0;
        }
    }

    return 0;
}

/*!
 * @brief A time set by node ID after another's rotation sets the open file's
 *
 * @param[in] seen  0 for no record of the file, 1 where a lookup stored its
 *                  new name since, 2 where its record lapsed
 * @returns 0, or the number of the step that failed
 */
static int change_after_anothers_rotation(int seen)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "app.log", 50, 0);
    fake.params_cnid = 50;

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (seen == 2) {
        cache_object(&fake.volume, "app.log", 50, 0, 0);
    }

    if (ml_open(&fake.volume, "/app.log", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    pthread_mutex_lock(&fake.lock);
    snprintf(fake.objects[0].name, sizeof(fake.objects[0].name), "app.log.1");
    put_object(&fake, 1, "app.log", 51, 0);
    pthread_mutex_unlock(&fake.lock);

    if (seen == 1) {
        cache_object(&fake.volume, "app.log.1", 50, 0, 0);
    } else if (seen == 2) {
        case_now += DIR_CACHE_DID_TTL + 1;
    }

    ret = ml_setattr_node(&fake.volume, 50, ML_SET_MTIME, 0, 0, 0, 978307200);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return 3;
    }

    return first_named(&fake, afpSetFileDirParms, 10, "app.log.1") ? 0 : 4;
}

/*!
 * @brief A change by node ID after a rotation, no record, uses the fallback
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_change_after_a_rotation_with_no_record(void)
{
    return change_after_anothers_rotation(0);
}

/*!
 * @brief A change by node ID after a rotation uses a later lookup's record
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_change_after_a_rotation_takes_the_new_record(void)
{
    return change_after_anothers_rotation(1);
}

/*!
 * @brief A change by node ID after a rotation, record lapsed, uses the fallback
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_change_after_a_rotation_past_its_record(void)
{
    return change_after_anothers_rotation(2);
}

/*!
 * @brief An open file this mount unlinked reports no link through its handle
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlinked_open_file_reports_no_link(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct ml_target t = { AFP_ROOT_DID, "f", "f" };
    struct ml_tail tail;
    struct stat st;
    int rc;
    int ret;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);
    /* FPGetForkParms answers the open's node ID. */
    fake.params_cnid = 70;

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    rc = ml_unlink_at(&fake.volume, &t, &tail);
    ml_tail_run(&tail);
    ret = ml_getattr_node(&fake.volume, 70, 0, fp, &st);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return rc == 0 && ret == 0 && st.st_nlink == 0 ? 0 : 3;
}

/*!
 * @brief An open file this mount unlinked reports no link past a new session,
 *        and its hidden file goes at its close
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlinked_open_file_has_no_link_past_a_new_session(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct ml_target t = { AFP_ROOT_DID, "f", "f" };
    struct ml_tail tail;
    struct stat st;
    unsigned int deletes;
    int rc;
    int ret;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    rc = ml_unlink_at(&fake.volume, &t, &tail);
    ml_tail_run(&tail);
    /* A new session's start forgets every fork. */
    forget_open_forks(&fake.volume);
    ret = ml_getattr_node(&fake.volume, 70, 0, fp, &st);
    deletes = afp_fake_server_count(&fake, afpDelete);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (rc != 0 || ret != 0 || st.st_nlink != 0) {
        return 3;
    }

    return afp_fake_server_received(&fake, afpDelete) == deletes + 1 ? 0 : 4;
}

/*!
 * @brief A file at another client's hidden name, opened here, keeps its link
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_file_at_anothers_hidden_name_keeps_its_link(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat by_handle;
    struct stat by_node;
    int handle_ret;
    int node_ret;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, ".fuse_hidden0000002a00000001", 42, 0);
    fake.params_cnid = 42;

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/.fuse_hidden0000002a00000001", O_RDONLY,
                &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    handle_ret = ml_getattr_node(&fake.volume, 42, 0, fp, &by_handle);
    node_ret = ml_getattr_node(&fake.volume, 42, 0, NULL, &by_node);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (handle_ret != 0 || node_ret != 0) {
        return 3;
    }

    return by_handle.st_nlink == 1 && by_node.st_nlink == 1 ? 0 : 4;
}

/*!
 * @brief An unlink of a closed file is FPDelete alone
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlink_of_a_closed_file_deletes_it(void)
{
    struct afp_fake_server fake;
    struct ml_target t = { AFP_ROOT_DID, "f", "f" };
    struct ml_tail tail;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "f", 70, 0, 0);
    rc = ml_unlink_at(&fake.volume, &t, &tail);
    ml_tail_run(&tail);
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return fake.ncommands == 1 && fake.commands[0] == afpDelete
           && cnid_at(&fake, "f") == 0 ? 0 : 3;
}

/*!
 * @brief An open rename-inhibited file's unlink answers EPERM, sending nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlink_of_an_inhibited_open_file(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct ml_target t = { AFP_ROOT_DID, "f", "f" };
    struct ml_tail tail;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    cache_object(&fake.volume, "f", 70, 0, kFPRenameInhibitBit);
    rc = ml_unlink_at(&fake.volume, &t, &tail);
    ml_tail_run(&tail);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return rc == -EPERM && cnid_at(&fake, "f") == 70
           && afp_fake_server_received(&fake, afpMoveAndRename) == 0
           && afp_fake_server_received(&fake, afpDelete) == 0 ? 0 : 3;
}

/*!
 * @brief An unlink of an open file delete-inhibited since its record moves it
 *        back from the hidden name and answers EPERM
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlink_of_a_file_inhibited_since_its_record(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct ml_target t = { AFP_ROOT_DID, "f", "f" };
    struct ml_tail tail;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);
    /* afpd tests delete-inhibit at the delete alone. */
    fake.refusals[0].command = afpDelete;
    fake.refusals[0].nth = 0;
    fake.refusals[0].code = kFPObjectLocked;

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    cache_object(&fake.volume, "f", 70, 0, 0);
    pthread_mutex_lock(&fake.lock);
    fake.objects[0].attributes = kFPDeleteInhibitBit;
    pthread_mutex_unlock(&fake.lock);
    rc = ml_unlink_at(&fake.volume, &t, &tail);
    ml_tail_run(&tail);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return rc == -EPERM && cnid_at(&fake, "f") == 70
           && afp_fake_server_received(&fake, afpMoveAndRename) == 2
           && afp_fake_server_received(&fake, afpDelete) == 0 ? 0 : 3;
}

/*!
 * @brief A move to a name cached free refused with kFPObjectExists answers
 *        EINVAL with nothing there, and with a file there hides it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_free_name_move_that_met_an_object(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    /* A name the server refuses, as afpd a vetoed one */
    fake.refusals[0].command = afpMoveAndRename;
    fake.refusals[0].nth = 0;
    fake.refusals[0].code = kFPObjectExists;

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    dir_cache_insert_negative(&fake.volume, AFP_ROOT_DID, "._c",
                              dir_cache_changes(&fake.volume));
    rc = ml_rename(&fake.volume, "/a", "/._c");
    afp_fake_server_stop(&fake);

    if (rc != -EINVAL || fake.ncommands != 2
            || fake.commands[0] != afpMoveAndRename
            || fake.commands[1] != afpGetFileDirParms) {
        return 2;
    }

    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "c", 62, 0);

    if (change_start(&fake) != 0) {
        return 3;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    dir_cache_insert_negative(&fake.volume, AFP_ROOT_DID, "c",
                              dir_cache_changes(&fake.volume));
    rc = ml_rename(&fake.volume, "/a", "/c");
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 4;
    }

    return cnid_at(&fake, "c") == 60 && cnid_at(&fake, "a") == 0
           && hidden_left(&fake) == 0
           && afp_fake_server_received(&fake, afpDelete) == 1 ? 0 : 5;
}

/* An open by node ID run on a thread of its own */
struct node_open {
    struct afp_volume *volume;
    struct afp_file_info *fp;
    int result;
    pthread_t thread;
};

/*!
 * @brief Open node 70 for reading, for a case's thread
 *
 * @param[in,out] arg  the struct node_open
 * @returns NULL
 */
static void *open_apart(void *arg)
{
    struct node_open *o = arg;
    o->result = ml_open_node(o->volume, 70, 0, O_RDONLY, &o->fp);
    return NULL;
}

/*! @brief A change on a case's thread: an unlink, or a rename over a file */
struct change_on_thread {
    struct afp_volume *volume;
    struct ml_target from;  /*!< the rename's source, unused by an unlink */
    struct ml_target to;    /*!< the unlinked file, or the destination */
    int rename;             /*!< 1 for the rename, 0 for the unlink */
    int result;
    pthread_t thread;
};

/*!
 * @brief Run a change and its tail, for a case's thread
 *
 * @param[in,out] arg  the struct change_on_thread
 * @returns NULL
 */
static void *change_apart(void *arg)
{
    struct change_on_thread *c = arg;
    struct ml_tail tail;
    c->result = c->rename
                ? ml_rename_flags_at(c->volume, &c->from, &c->to,
                                     ML_RENAME_REPLACE, &tail)
                : ml_unlink_at(c->volume, &c->to, &tail);
    ml_tail_run(&tail);
    return NULL;
}

/*!
 * @brief A folder attribute's length then value by node ID: one FPGetExtAttr
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_folder_attribute_by_node_asks_once(void)
{
    struct afp_fake_server fake;
    char value[8];
    int length;
    int got = -1;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "d", 70, 1);
    fake.xattr_value = "value";

    if (change_start(&fake) != 0) {
        return 1;
    }

    fake.volume.attributes |= kSupportsExtAttrs;
    cache_object(&fake.volume, "d", 70, 1, 0);
    length = ml_getxattr_node(&fake.volume, 70, "user.k", NULL, 0);

    if (length == 5) {
        got = ml_getxattr_node(&fake.volume, 70, "user.k", value,
                               sizeof(value));
    }

    afp_fake_server_stop(&fake);

    if (length != 5 || got != 5 || memcmp(value, "value", 5) != 0) {
        return 2;
    }

    return afp_fake_server_received(&fake, afpGetExtAttr) == 1 ? 0 : 3;
}

/*!
 * @brief A root getattr with no record stores one, which answers the next
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_root_getattr_stores_its_record(void)
{
    struct afp_fake_server fake;
    struct stat st;
    unsigned int reads = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    /* The root, which a read by its own ID finds */
    fake.objects[0].did = 1;
    snprintf(fake.objects[0].name, sizeof(fake.objects[0].name), "vol");
    fake.objects[0].cnid = AFP_ROOT_DID;
    fake.objects[0].isdir = 1;

    if (change_start(&fake) != 0) {
        return 1;
    }

    rc = ml_getattr_node(&fake.volume, AFP_ROOT_DID, 0, NULL, &st);

    if (rc == 0) {
        reads = afp_fake_server_count(&fake, afpGetFileDirParms);
        rc = ml_getattr_node(&fake.volume, AFP_ROOT_DID, 0, NULL, &st);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0 || !S_ISDIR(st.st_mode)) {
        return 2;
    }

    return reads == 1 && afp_fake_server_received(&fake, afpGetFileDirParms)
           == reads ? 0 : 3;
}

/*!
 * @brief On a server that may run requests at once, a folder cached as a file
 *        renamed over a file moves back: the reads wait for the move
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_folder_cached_as_a_file_on_a_server_out_of_order(void)
{
    struct afp_fake_server fake;
    struct change_on_thread c = { .result = -1 };
    struct timespec pause = { 0, 100000000 };
    const struct afp_fake_object *a;
    const struct afp_fake_object *b;
    int changing;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 62, 1);
    put_object(&fake, 1, "b", 61, 0);
    /* The pair's move, held aside while the requests after it are answered */
    fake.hold = afpMoveAndRename;
    fake.hold_skip = 1;
    fake.hold_aside = 1;

    if (change_start(&fake) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;
    cache_object(&fake.volume, "a", 60, 0, 0);
    cache_object(&fake.volume, "b", 61, 0, 0);
    c.volume = &fake.volume;
    c.rename = 1;
    c.from = (struct ml_target) {
        AFP_ROOT_DID, "a", "a"
    };
    c.to = (struct ml_target) {
        AFP_ROOT_DID, "b", "b"
    };
    changing = pthread_create(&c.thread, NULL, change_apart, &c) == 0;

    if (!changing || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else {
        /* Time for the server to answer any request sent behind the move */
        nanosleep(&pause, NULL);
    }

    afp_fake_server_release(&fake);

    if (changing) {
        pthread_join(c.thread, NULL);
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && c.result != -ENOTDIR) {
        ret = 3;
    }

    a = afp_fake_server_object(&fake, AFP_ROOT_DID, "a");
    b = afp_fake_server_object(&fake, AFP_ROOT_DID, "b");

    if (ret == 0 && (a == NULL || !a->isdir || a->cnid != 62 || b == NULL
                     || b->isdir || b->cnid != 61 || hidden_left(&fake) != 0)) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A getattr by node ID of two open files goes by each file's own fork
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_two_open_files_answer_by_their_own_forks(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *a = NULL;
    struct afp_file_info *b = NULL;
    struct stat sa;
    struct stat sb;
    unsigned int reads;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 0);
    fake.forks_numbered = 1;

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/a", O_RDONLY, &a) != 0) {
        a = NULL;
        ret = 2;
    } else if (ml_open(&fake.volume, "/b", O_RDONLY, &b) != 0) {
        b = NULL;
        ret = 2;
    } else if (a->forkid == b->forkid) {
        ret = 3;
    } else {
        /* No record: each getattr goes by its file's open fork. */
        dir_cache_remove(&fake.volume, AFP_ROOT_DID, "a");
        dir_cache_remove(&fake.volume, AFP_ROOT_DID, "b");
        reads = afp_fake_server_count(&fake, afpGetFileDirParms)
                + afp_fake_server_count(&fake, afpResolveID);

        if (ml_getattr_node(&fake.volume, 60, 0, NULL, &sa) != 0
                || ml_getattr_node(&fake.volume, 61, 0, NULL, &sb) != 0) {
            ret = 4;
        } else if (sa.st_ino != 60 || sb.st_ino != 61
                   || afp_fake_server_count(&fake, afpGetFileDirParms)
                   + afp_fake_server_count(&fake, afpResolveID) != reads) {
            ret = 5;
        }
    }

    if (a) {
        ml_close(&fake.volume, a);
        fork_record_put(a);
    }

    if (b) {
        ml_close(&fake.volume, b);
        fork_record_put(b);
    }

    afp_fake_server_stop(&fake);
    return ret == 0 && afp_fake_server_received(&fake, afpGetForkParms) != 2
           ? 6 : ret;
}

/*!
 * @brief An unlink beside an open listed but not sent waits for the open,
 *        then hides the file, whose fork reads and whose close deletes it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlink_waits_for_a_listed_open(void)
{
    struct afp_fake_server fake;
    struct node_open o = { .result = -1 };
    struct change_on_thread c = { .result = -1 };
    struct timespec pause = { 0, 50000000 };
    unsigned int listed = point_count(AFPC_POINT_OPEN_LISTED);
    unsigned int locks = point_count(AFPC_POINT_RENAME_LOCK);
    char got[4];
    int opening;
    int changing = 0;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);
    fake.objects[0].data = 1;
    fake.read_file = 1;
    fake.data_length = sizeof(got);

    if (change_start(&fake) != 0) {
        return 1;
    }

    /* A read goes by the session's quantum. */
    fake.server->quantum = 64U * 1024U;
    cache_object(&fake.volume, "f", 70, 0, 0);
    o.volume = &fake.volume;
    c.volume = &fake.volume;
    c.to = (struct ml_target) {
        AFP_ROOT_DID, "f", "f"
    };
    point_hold(AFPC_POINT_OPEN_LISTED);
    opening = pthread_create(&o.thread, NULL, open_apart, &o) == 0;

    if (!opening || point_await(AFPC_POINT_OPEN_LISTED, listed) != 0) {
        ret = 2;
    } else {
        changing = pthread_create(&c.thread, NULL, change_apart, &c) == 0;

        /* The unlink waits for the open's read hold. */
        if (!changing || point_await(AFPC_POINT_RENAME_LOCK, locks) != 0) {
            ret = 3;
        } else {
            nanosleep(&pause, NULL);
            ret = afp_fake_server_count(&fake, afpMoveAndRename) == 0
                  && afp_fake_server_count(&fake, afpDelete) == 0 ? 0 : 4;
        }
    }

    point_hold(-1);

    if (opening) {
        pthread_join(o.thread, NULL);
    }

    if (changing) {
        pthread_join(c.thread, NULL);
    }

    if (ret == 0 && (o.result != 0 || c.result != 0)) {
        ret = 5;
    } else if (ret == 0
               && (afp_fake_server_count(&fake, afpMoveAndRename) != 1
                   || afp_fake_server_count(&fake, afpDelete) != 0)) {
        ret = 6;
    } else if (ret == 0 && ml_read(&fake.volume, got, sizeof(got), 0, o.fp,
                                   &eof) != (int) sizeof(got)) {
        ret = 7;
    }

    if (o.result == 0) {
        ml_close(&fake.volume, o.fp);
        fork_record_put(o.fp);
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && (cnid_at(&fake, "f") != 0 || hidden_left(&fake) != 0
                     || afp_fake_server_received(&fake, afpDelete) != 1)) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A last close between an unlink's test of the forks and its hide
 *        leaves no hidden file, the hide marking no fork
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_close_between_the_hide_test_and_the_move(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct change_on_thread c = { .result = -1 };
    unsigned int tested = point_count(AFPC_POINT_HIDE_TESTED);
    int changing;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    c.volume = &fake.volume;
    c.to = (struct ml_target) {
        AFP_ROOT_DID, "f", "f"
    };
    point_hold(AFPC_POINT_HIDE_TESTED);
    changing = pthread_create(&c.thread, NULL, change_apart, &c) == 0;

    if (!changing || point_await(AFPC_POINT_HIDE_TESTED, tested) != 0) {
        ret = 3;
    }

    /* The last close takes the list's lock alone. */
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    point_hold(-1);

    if (changing) {
        pthread_join(c.thread, NULL);
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && c.result != 0) {
        ret = 4;
    } else if (ret == 0
               && (cnid_at(&fake, "f") != 0 || hidden_left(&fake) != 0
                   || afp_fake_server_received(&fake, afpMoveAndRename) != 1
                   || afp_fake_server_received(&fake, afpDelete) != 1)) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A move and its move back refused at a name another client took
 *        leave the hidden file, logged, and answer EIO
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_move_and_move_back_leave_the_hidden_file(void)
{
    struct afp_fake_server fake;
    struct change_on_thread c = { .result = -1 };
    int changing;
    int logged_it;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "a", 60, 0);
    put_object(&fake, 1, "b", 61, 0);
    /* The pair's move, held while the other client takes the name */
    fake.hold = afpMoveAndRename;
    fake.hold_skip = 1;
    forget_log();

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "a", 60, 0, 0);
    cache_object(&fake.volume, "b", 61, 0, 0);
    c.volume = &fake.volume;
    c.rename = 1;
    c.from = (struct ml_target) {
        AFP_ROOT_DID, "a", "a"
    };
    c.to = (struct ml_target) {
        AFP_ROOT_DID, "b", "b"
    };
    changing = pthread_create(&c.thread, NULL, change_apart, &c) == 0;

    if (!changing || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else {
        pthread_mutex_lock(&fake.lock);
        put_object(&fake, 2, "b", 70, 0);
        pthread_mutex_unlock(&fake.lock);
    }

    /* Once released, the move back meets the file too. */
    afp_fake_server_release(&fake);

    if (changing) {
        pthread_join(c.thread, NULL);
    }

    afp_fake_server_stop(&fake);
    pthread_mutex_lock(&logged_lock);
    logged_it = strstr(logged, "may be left on the server") != NULL;
    pthread_mutex_unlock(&logged_lock);

    if (ret == 0 && (c.result != -EIO || !logged_it)) {
        ret = 3;
    } else if (ret == 0 && (cnid_at(&fake, "a") != 60
                            || cnid_at(&fake, "b") != 70
                            || hidden_left(&fake) != 1)) {
        ret = 4;
    } else if (ret == 0
               && (afp_fake_server_received(&fake, afpMoveAndRename) != 3
                   || afp_fake_server_received(&fake, afpDelete) != 0)) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief An open of a replaced node ID before its hidden delete answers ESTALE
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_of_a_replaced_node_before_its_delete(void)
{
    struct afp_fake_server fake;
    struct node_open o = { .result = -1 };
    struct change_on_thread c = { .result = -1 };
    struct timespec pause = { 0, 100000000 };
    unsigned int deletes = point_count(AFPC_POINT_HIDDEN_DELETE);
    unsigned int locks = point_count(AFPC_POINT_OPEN_LOCK);
    int changing;
    int opening = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "s", 71, 0);
    put_object(&fake, 1, "f", 70, 0);

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "s", 71, 0, 0);
    cache_object(&fake.volume, "f", 70, 0, 0);
    o.volume = &fake.volume;
    c.volume = &fake.volume;
    c.rename = 1;
    c.from = (struct ml_target) {
        AFP_ROOT_DID, "s", "s"
    };
    c.to = (struct ml_target) {
        AFP_ROOT_DID, "f", "f"
    };
    point_hold(AFPC_POINT_HIDDEN_DELETE);
    changing = pthread_create(&c.thread, NULL, change_apart, &c) == 0;

    if (!changing || point_await(AFPC_POINT_HIDDEN_DELETE, deletes) != 0) {
        ret = 2;
    } else {
        /* The open of node 70 waits for the rename's write hold. */
        opening = pthread_create(&o.thread, NULL, open_apart, &o) == 0;
        ret = opening && point_await(AFPC_POINT_OPEN_LOCK, locks) == 0 ? 0 : 3;
        nanosleep(&pause, NULL);
    }

    point_hold(-1);

    if (changing) {
        pthread_join(c.thread, NULL);
    }

    if (opening) {
        pthread_join(o.thread, NULL);
    }

    if (ret == 0 && c.result != 0) {
        ret = 4;
    } else if (ret == 0 && o.result != -ESTALE) {
        ret = 5;
    }

    if (o.result == 0) {
        ml_close(&fake.volume, o.fp);
        fork_record_put(o.fp);
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && (cnid_at(&fake, "f") != 71 || hidden_left(&fake) != 0)) {
        ret = 6;
    }

    return ret;
}

/*! @brief A readlink of node ID 70 on a case's thread */
struct link_read {
    struct afp_volume *volume;
    char target[16];
    int result;
    pthread_t thread;
};

/*!
 * @brief Read link 70, for a case's thread
 *
 * @param[in,out] arg  the struct link_read
 * @returns NULL
 */
static void *readlink_apart(void *arg)
{
    struct link_read *r = arg;
    r->result = ml_readlink_node(r->volume, 70, r->target, sizeof(r->target));
    return NULL;
}

/*!
 * @brief An unlink of a link a readlink holds hides it until the readlink ends
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlink_of_a_link_beside_its_readlink(void)
{
    struct afp_fake_server fake;
    struct link_read r = { .result = -1 };
    struct ml_target t = { AFP_ROOT_DID, "l", "l" };
    struct ml_tail tail;
    unsigned int shorts = point_count(AFPC_POINT_SHORT_FORK);
    int reading;
    int rc = -1;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "l", 70, 0);
    fake.read_data = "target";

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "l", 70, 0, 0);
    r.volume = &fake.volume;
    point_hold(AFPC_POINT_SHORT_FORK);
    reading = pthread_create(&r.thread, NULL, readlink_apart, &r) == 0;

    if (!reading || point_await(AFPC_POINT_SHORT_FORK, shorts) != 0) {
        ret = 2;
    } else {
        rc = ml_unlink_at(&fake.volume, &t, &tail);
        ml_tail_run(&tail);
        ret = rc == 0 && afp_fake_server_count(&fake, afpMoveAndRename) == 1
              && afp_fake_server_count(&fake, afpDelete) == 0 ? 0 : 3;
    }

    point_hold(-1);

    if (reading) {
        pthread_join(r.thread, NULL);
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && (r.result != 0 || strcmp(r.target, "target") != 0)) {
        ret = 4;
    } else if (ret == 0 && (afp_fake_server_received(&fake, afpDelete) != 1
                            || cnid_at(&fake, "l") != 0
                            || hidden_left(&fake) != 0)) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief An open listed before a connection's end whose reconnect starts a
 *        new session is never sent: it answers EIO, its record off the list
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_listed_before_a_new_session(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct node_open o = { .result = -1 };
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int listed = point_count(AFPC_POINT_OPEN_LISTED);
    unsigned int woke = point_count(AFPC_POINT_END_WOKE);
    unsigned int opens = 0;
    int opening;
    int off;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "file", 59, 0);
    put_object(&fake, 1, "f", 70, 0);
    /* The root, which the volume's connect reads by its own ID */
    fake.objects[2].did = 1;
    snprintf(fake.objects[2].name, sizeof(fake.objects[2].name), "vol");
    fake.objects[2].cnid = AFP_ROOT_DID;
    fake.objects[2].isdir = 1;
    fake.file_params = 1;
    fake.table = 1;
    fake.status_flags |= kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;
    /* The reconnect's session is a new one. */
    fake.refuse = afpDisconnectOldSession;
    fake.refusal = kFPMiscErr;

    if (afp_fake_server_listen(&fake) != 0) {
        return 1;
    }

    server = afp_fake_server_mount(&fake, 0, 0, 0, "/file", &volume, &fp);

    if (!server) {
        afp_fake_server_stop_listening(&fake);
        return 2;
    }

    ml_close(volume, fp);
    fork_record_put(fp);
    cache_object(volume, "f", 70, 0, 0);
    o.volume = volume;
    point_hold(AFPC_POINT_OPEN_LISTED);
    opening = pthread_create(&o.thread, NULL, open_apart, &o) == 0;

    if (!opening || point_await(AFPC_POINT_OPEN_LISTED, listed) != 0) {
        ret = 3;
    } else {
        opens = afp_fake_server_count(&fake, afpOpenFork);
        afp_fake_server_drop(&fake);

        if (point_await(AFPC_POINT_END_WOKE, woke) != 0
                || afp_server_reconnect(server, mesg, &len, sizeof(mesg))
                != 0) {
            ret = 4;
        }
    }

    point_hold(-1);

    if (opening) {
        pthread_join(o.thread, NULL);
    }

    pthread_mutex_lock(&volume->open_forks_mutex);
    off = volume->open_forks == NULL;
    pthread_mutex_unlock(&volume->open_forks_mutex);

    if (ret == 0 && o.result != -EIO) {
        ret = 5;
    } else if (ret == 0
               && (!off || afp_fake_server_count(&fake, afpOpenFork) != opens)) {
        ret = 6;
    }

    if (o.result == 0) {
        ml_close(volume, o.fp);
        fork_record_put(o.fp);
    }

    afp_server_remove(server);
    afp_fake_server_stop_listening(&fake);
    /* The mount's login, the reconnect's, and the new session's */
    return ret == 0 && afp_fake_server_received(&fake, afpLogin) != 3 ? 7
           : ret;
}

/*!
 * @brief An open by node ID lists its record before its send, with fork 0,
 *        and holds no part of the open lock while its reply is out
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_open_by_node_lists_its_record_first(void)
{
    struct afp_fake_server fake;
    struct node_open o = { .result = -1 };
    int listed = 0;
    int locked = -1;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);
    fake.hold = afpOpenFork;

    if (change_start(&fake) != 0) {
        return 1;
    }

    cache_object(&fake.volume, "f", 70, 0, 0);
    o.volume = &fake.volume;

    if (pthread_create(&o.thread, NULL, open_apart, &o) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else {
        /* The opener lets the read hold go just after its send, which the
         * fake server may hold first. */
        for (int tries = 0; tries < 5000 && locked != 0; tries++) {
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
            listed = p && p->forkid == 0 && p->cnid == 70
                     && strcmp(p->basename, "f") == 0;
            pthread_mutex_unlock(&fake.volume.open_forks_mutex);
            pthread_rwlock_unlock(&fake.volume.open_lock);
        }

        ret = locked == 0 && listed ? 0 : 4;
    }

    afp_fake_server_release(&fake);
    pthread_join(o.thread, NULL);

    if (ret == 0 && (o.result != 0
                     || o.fp->forkid != AFP_FAKE_SERVER_FORK)) {
        ret = 5;
    }

    if (o.result == 0) {
        ml_close(&fake.volume, o.fp);
        fork_record_put(o.fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/* The bytes of the source a server copy takes whole */
#define COPY_BYTES (8U * 1024U * 1024U)

/*!
 * @brief Copy s into a new file d by the target form, and run its tail
 *
 * @param[in,out] fake    the fake server, zeroed with its refusals set
 * @param[out]    copied  receives the copy's answer
 * @returns 0, or -1 where a step before the copy fails
 */
static int copy_created(struct afp_fake_server *fake, ssize_t *copied)
{
    struct afp_file_info *fp_in = NULL;
    struct afp_file_info *fp_out = NULL;
    struct ml_tail tail;
    put_object(fake, 0, "s", 80, 0);
    fake->objects[0].data = 7;
    fake->data_length = COPY_BYTES;
    fake->read_file = 1;

    if (change_start(fake) != 0) {
        return -1;
    }

    fake->server->flags |= kSupportsCopyfile;
    /* A copy through the client goes a quantum at a time, each write within
     * the fake server's longest request. */
    fake->server->quantum = 32768;

    if (ml_open(&fake->volume, "/s", O_RDONLY, &fp_in) != 0
            || create_open_path(&fake->volume, "/d", O_RDWR, 0644, &fp_out)
            != 0) {
        if (fp_in) {
            ml_close(&fake->volume, fp_in);
            fork_record_put(fp_in);
        }

        afp_fake_server_stop(fake);
        return -1;
    }

    *copied = ml_copy_range_at(&fake->volume, fp_in, 0, fp_out, 0, COPY_BYTES,
                               SIZE_MAX, &tail);
    ml_tail_run(&tail);
    ml_close(&fake->volume, fp_out);
    fork_record_put(fp_out);
    ml_close(&fake->volume, fp_in);
    fork_record_put(fp_in);
    afp_fake_server_stop(fake);
    return 0;
}

/*!
 * @brief A server copy by exchange keeps the destination's node ID, the
 *        exchange naming it first and the tail deleting the hidden file
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_copy_by_exchange_keeps_the_node_id(void)
{
    struct afp_fake_server fake;
    const struct afp_fake_object *d;
    ssize_t copied = -1;
    memset(&fake, 0, sizeof(fake));

    if (copy_created(&fake, &copied) != 0) {
        return 1;
    }

    if (copied != (ssize_t) COPY_BYTES) {
        return 2;
    }

    d = afp_fake_server_object(&fake, AFP_ROOT_DID, "d");

    if (!d || d->cnid != 900 || d->data != 7 || hidden_left(&fake) != 0) {
        return 3;
    }

    if (!first_named(&fake, afpExchangeFiles, 12, "d")) {
        return 4;
    }

    return afp_fake_server_received(&fake, afpCopyFile) == 1
           && afp_fake_server_received(&fake, afpExchangeFiles) == 1
           && afp_fake_server_received(&fake, afpDelete) == 1
           && afp_fake_server_received(&fake, afpWriteExt) == 0 ? 0 : 5;
}

/*!
 * @brief On a volume that folds case, a server copy onto a file open under
 *        another spelling goes through the client
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_copy_onto_a_file_open_under_another_spelling(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp_in = NULL;
    struct afp_file_info *fp_out = NULL;
    struct afp_file_info *other = NULL;
    struct ml_tail tail;
    ssize_t copied = -1;
    memset(&fake, 0, sizeof(fake));
    fake.table_folds_case = 1;
    put_object(&fake, 0, "s", 80, 0);
    fake.objects[0].data = 7;
    fake.data_length = COPY_BYTES;
    fake.read_file = 1;

    if (change_start(&fake) != 0) {
        return 1;
    }

    fake.server->flags |= kSupportsCopyfile;
    fake.server->quantum = 32768;

    if (ml_open(&fake.volume, "/s", O_RDONLY, &fp_in) == 0
            && create_open_path(&fake.volume, "/d", O_RDWR, 0644, &fp_out)
            == 0 && ml_open(&fake.volume, "/D", O_RDWR, &other) == 0) {
        copied = ml_copy_range_at(&fake.volume, fp_in, 0, fp_out, 0,
                                  COPY_BYTES, SIZE_MAX, &tail);
        ml_tail_run(&tail);
    }

    for (unsigned int i = 0; i < 3; i++) {
        struct afp_file_info *fp = i == 0 ? other : i == 1 ? fp_out : fp_in;

        if (fp) {
            ml_close(&fake.volume, fp);
            fork_record_put(fp);
        }
    }

    afp_fake_server_stop(&fake);

    if (!other) {
        return 2;
    }

    return copied > 0 && afp_fake_server_received(&fake, afpCopyFile) == 0
           && afp_fake_server_received(&fake, afpWriteExt) > 0 ? 0 : 3;
}

/*!
 * @brief A copy whose exchange went unanswered answers EIO, d's record gone; a
 *        copy made reopens first, its tail deleting the hidden file it made
 *
 * @param[in] taken  0 for a copy made, 1 for a taken hidden name whose file
 *                   the exchange swapped in, 2 for one the exchange refused
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_copy_answers_eio(int taken)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *fp_in = NULL;
    struct afp_file_info *fp_out = NULL;
    const struct afp_fake_object *d;
    struct afp_dirent e;
    struct ml_tail tail;
    unsigned int opens;
    ssize_t copied;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "file", 59, 0);
    put_object(&fake, 1, "s", 80, 0);
    fake.objects[1].data = 7;
    fake.copy_taken = taken ? 5 : 0;

    if (taken == 2) {
        fake.refusals[0].command = afpExchangeFiles;
        fake.refusals[0].nth = 0;
        fake.refusals[0].code = kFPMiscErr;
    }

    /* The root, which the volume's connect reads by its own ID */
    fake.objects[2].did = 1;
    snprintf(fake.objects[2].name, sizeof(fake.objects[2].name), "vol");
    fake.objects[2].cnid = AFP_ROOT_DID;
    fake.objects[2].isdir = 1;
    fake.file_params = 1;
    fake.table = 1;
    fake.data_length = COPY_BYTES;
    fake.read_file = 1;
    fake.status_flags |= kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;

    if (afp_fake_server_listen(&fake) != 0) {
        return 1;
    }

    server = afp_fake_server_mount(&fake, 0, 0, 0, "/file", &volume, &fp);

    if (!server) {
        afp_fake_server_stop_listening(&fake);
        return 1;
    }

    ml_close(volume, fp);
    fork_record_put(fp);
    server->flags |= kSupportsCopyfile;
    server->quantum = 32768;

    if (ml_open(volume, "/s", O_RDONLY, &fp_in) != 0
            || create_open_path(volume, "/d", O_RDWR, 0644, &fp_out) != 0) {
        ret = 2;
    } else {
        cache_object(volume, "d", fp_out->cnid, 0, 0);
        pthread_mutex_lock(&fake.lock);
        fake.drop = afpExchangeFiles;
        pthread_mutex_unlock(&fake.lock);
        opens = afp_fake_server_count(&fake, afpOpenFork);
        copied = ml_copy_range_at(volume, fp_in, 0, fp_out, 0, COPY_BYTES,
                                  SIZE_MAX, &tail);

        if (copied != -EIO) {
            ret = 3;
        } else if (afp_fake_server_count(&fake, afpOpenFork)
                   != opens + !taken) {
            ret = 4;
        } else if (dir_cache_lookup(volume, AFP_ROOT_DID, "d", &e)
                   & DIR_CACHE_STAT) {
            /* The exchange may have given the name the copy. */
            ret = 6;
        }

        ml_tail_run(&tail);
    }

    if (fp_out) {
        ml_close(volume, fp_out);
        fork_record_put(fp_out);
    }

    if (fp_in) {
        ml_close(volume, fp_in);
        fork_record_put(fp_in);
    }

    afp_server_remove(server);
    afp_fake_server_stop_listening(&fake);
    d = afp_fake_server_object(&fake, AFP_ROOT_DID, "d");

    if (ret == 0 && hidden_left(&fake) != (taken ? 1U : 0U)) {
        ret = 5;
    } else if (ret == 0 && taken
               && (afp_fake_server_received(&fake, afpDelete) != 0 || !d
                   || d->data != (taken == 1 ? 5U : 0U))) {
        /* The exchange done gave d the taken name's file. */
        ret = 7;
    }

    if (ret != 0) {
        printf("# hidden names %u, deletes %u, d's tag %u\n",
               hidden_left(&fake), afp_fake_server_received(&fake, afpDelete),
               d ? d->data : 0U);
    }

    return ret;
}

/*!
 * @brief A refused copy or exchange leaves no hidden file and copies through
 *        the client into the open destination
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_copy_or_exchange_goes_through_the_client(void)
{
    static const uint8_t refused[2] = { afpCopyFile, afpExchangeFiles };

    for (int i = 0; i < 2; i++) {
        struct afp_fake_server fake;
        const struct afp_fake_object *d;
        ssize_t copied = -1;
        memset(&fake, 0, sizeof(fake));
        fake.refusals[0].command = refused[i];
        fake.refusals[0].nth = 0;
        fake.refusals[0].code = kFPAccessDenied;

        if (copy_created(&fake, &copied) != 0) {
            return 1;
        }

        d = afp_fake_server_object(&fake, AFP_ROOT_DID, "d");

        if (copied <= 0) {
            return 10 + 10 * i + (copied < 0 ? 1 : 0);
        }

        if (!d || d->cnid != 900 || d->data != 0) {
            return 12 + 10 * i;
        }

        if (hidden_left(&fake) != 0
                || afp_fake_server_received(&fake, afpWriteExt) == 0
                || afp_fake_server_received(&fake, afpDelete) != (unsigned) i) {
            return 13 + 10 * i;
        }
    }

    return 0;
}

/*!
 * @brief A copy whose hidden name is taken, the exchange swapping that file in,
 *        answers EIO where the swap back is refused, copying nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_swap_back_answers_eio(void)
{
    struct afp_fake_server fake;
    const struct afp_fake_object *d;
    ssize_t copied = 0;
    memset(&fake, 0, sizeof(fake));
    fake.copy_taken = 5;
    fake.refusals[0].command = afpExchangeFiles;
    fake.refusals[0].nth = 1;
    fake.refusals[0].code = kFPMiscErr;

    if (copy_created(&fake, &copied) != 0) {
        return 1;
    }

    if (copied != -EIO) {
        return 2;
    }

    d = afp_fake_server_object(&fake, AFP_ROOT_DID, "d");
    return d && d->cnid == 900 && d->data == 5 && hidden_left(&fake) == 1
           && afp_fake_server_received(&fake, afpWriteExt) == 0 ? 0 : 3;
}

/*!
 * @brief How many hidden names the running server's table holds
 *
 * @param[in] fake  the fake server, running
 * @returns the hidden files
 */
static unsigned int hidden_now(struct afp_fake_server *fake)
{
    unsigned int n;
    pthread_mutex_lock(&fake->lock);
    n = hidden_left(fake);
    pthread_mutex_unlock(&fake->lock);
    return n;
}

/*!
 * @brief An open by node ID a rename overtook leaves the hidden file to the
 *        fork holding it and marks no fork of the new file
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_overtaken_open_keeps_the_hidden_file(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *a = NULL;
    struct afp_file_info *b = NULL;
    struct node_open o = { .result = -1 };
    struct ml_target from = { AFP_ROOT_DID, "s", "s" };
    struct ml_target to = { AFP_ROOT_DID, "f", "f" };
    struct ml_tail tail;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    put_object(&fake, 0, "f", 70, 0);
    put_object(&fake, 1, "s", 71, 0);
    /* The second FPOpenFork, the open by node ID, waits aside. */
    fake.hold = afpOpenFork;
    fake.hold_skip = 1;
    fake.hold_aside = 1;

    if (change_start(&fake) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &a) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    cache_object(&fake.volume, "f", 70, 0, 0);
    cache_object(&fake.volume, "s", 71, 0, 0);
    o.volume = &fake.volume;

    if (pthread_create(&o.thread, NULL, open_apart, &o) != 0) {
        ml_close(&fake.volume, a);
        fork_record_put(a);
        afp_fake_server_stop(&fake);
        return 3;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    } else if (ml_rename_flags_at(&fake.volume, &from, &to,
                                  ML_RENAME_REPLACE, &tail) != 0) {
        ml_tail_run(&tail);
        ret = 5;
    } else {
        ml_tail_run(&tail);

        if (ml_open(&fake.volume, "/f", O_RDONLY, &b) != 0 || b->cnid != 71) {
            ret = 6;
        }
    }

    /* The open's reply is the new file's, whose fork it closes. */
    afp_fake_server_release(&fake);
    pthread_join(o.thread, NULL);

    if (ret == 0 && hidden_now(&fake) != 1) {
        ret = 7;
    } else if (ret == 0 && (fork_node_hidden(&fake.volume, 71)
                            || !fork_node_hidden(&fake.volume, 70))) {
        ret = 8;
    }

    if (o.result == 0) {
        ml_close(&fake.volume, o.fp);
        fork_record_put(o.fp);
    }

    if (b) {
        ml_close(&fake.volume, b);
        fork_record_put(b);
    }

    ml_close(&fake.volume, a);
    fork_record_put(a);
    afp_fake_server_stop(&fake);

    if (ret != 0) {
        return ret;
    }

    return hidden_left(&fake) == 0 && cnid_at(&fake, "f") == 71 ? 0 : 9;
}

/* change_dropped()'s changes: a rename of a over b, a swap, a rename over a
 * stale record of b, one after take_next_hidden_name(), or a replace of
 * folder b by folder a, its nth move or its nth delete dropped */
#define DROPPED_RENAME 0
#define DROPPED_SWAP 1
#define DROPPED_STALE 2
#define DROPPED_TAKEN 3
#define DROPPED_FOLDER 4
#define DROPPED_FOLDER_DELETE 5

/*!
 * @brief Delete b behind its record, putting 70 at its next hidden name
 *
 * A rename of c over d shows the hidden names' counter first: its hidden
 * file's delete leaves the name in d's freed entry.
 *
 * @param[in,out] fake    the fake server, listening
 * @param[in,out] volume  the mounted volume
 * @returns 0, or -1 where the rename of c over d fails
 */
static int take_next_hidden_name(struct afp_fake_server *fake,
                                 struct afp_volume *volume)
{
    char name[sizeof(fake->objects[0].name)];
    unsigned int count;
    pthread_mutex_lock(&fake->lock);
    put_object(fake, 4, "c", 63, 0);
    put_object(fake, 5, "d", 64, 0);
    pthread_mutex_unlock(&fake->lock);

    if (ml_rename(volume, "/c", "/d") != 0) {
        return -1;
    }

    cache_object(volume, "b", 61, 0, 0);
    pthread_mutex_lock(&fake->lock);
    /* ".fuse_hidden", the node ID's eight digits, then the counter's */
    count = (unsigned int) strtoul(fake->objects[5].name + 20, NULL, 16);
    snprintf(name, sizeof(name), ".fuse_hidden%08x%08x", 61U, count + 1U);
    fake->objects[2].did = 0;
    put_object(fake, 6, name, 70, 0);
    pthread_mutex_unlock(&fake->lock);
    return 0;
}

/*!
 * @brief Make a change whose nth move or delete the server does, ending the
 *        connection
 *
 * @param[in,out] fake    the fake server, zeroed with its knobs set
 * @param[in]     nth     the move or delete dropped, from 0
 * @param[in]     change  a DROPPED_* change
 * @param[out]    rc      receives the change's answer
 * @returns 0, or -1 where the session cannot be made
 */
static int change_dropped(struct afp_fake_server *fake, uint8_t nth,
                          int change, int *rc)
{
    const uint8_t folders = change >= DROPPED_FOLDER;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct ml_target a;
    struct ml_target b;
    struct ml_tail tail;
    put_object(fake, 0, "file", 59, 0);
    put_object(fake, 1, "a", 60, folders);
    put_object(fake, 2, "b", change == DROPPED_STALE ? 62 : 61, folders);
    /* The root, which the volume's connect reads by its own ID */
    fake->objects[3].did = 1;
    snprintf(fake->objects[3].name, sizeof(fake->objects[3].name), "vol");
    fake->objects[3].cnid = AFP_ROOT_DID;
    fake->objects[3].isdir = 1;
    fake->file_params = 1;
    fake->table = 1;
    fake->status_flags |= kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;

    if (afp_fake_server_listen(fake) != 0) {
        return -1;
    }

    server = afp_fake_server_mount(fake, 0, 0, 0, "/file", &volume, &fp);

    if (!server) {
        afp_fake_server_stop_listening(fake);
        return -1;
    }

    ml_close(volume, fp);
    fork_record_put(fp);

    if (change == DROPPED_STALE) {
        cache_object(volume, "b", 61, 0, 0);
    }

    if (change == DROPPED_TAKEN && take_next_hidden_name(fake, volume) != 0) {
        afp_server_remove(server);
        afp_fake_server_stop_listening(fake);
        return -1;
    }

    pthread_mutex_lock(&fake->lock);
    fake->drop = change == DROPPED_FOLDER_DELETE ? afpDelete : afpMoveAndRename;
    fake->drop_nth = nth;
    pthread_mutex_unlock(&fake->lock);

    if (folders) {
        *rc = rename_flags_path(volume, "/a", "/b", ML_RENAME_REPLACE);
    } else if (change != DROPPED_SWAP) {
        *rc = ml_rename(volume, "/a", "/b");
    } else if ((*rc = ml_resolve(volume, "/a", &a)) == 0
               && (*rc = ml_resolve(volume, "/b", &b)) == 0) {
        *rc = ml_swap_at(volume, &a, &b, &tail);
        ml_tail_run(&tail);
    }

    afp_server_remove(server);
    afp_fake_server_stop_listening(fake);
    return 0;
}

/*!
 * @brief A pair whose move the server carried out unanswered answers EIO, and
 *        after the reconnect its tail finds it done and deletes the hidden file
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_pair_done_is_finished(void)
{
    struct afp_fake_server fake;
    int rc = 0;
    memset(&fake, 0, sizeof(fake));

    if (change_dropped(&fake, 1, DROPPED_RENAME, &rc) != 0) {
        return 1;
    }

    if (rc != -EIO) {
        return 2;
    }

    if (cnid_at(&fake, "b") != 60 || cnid_at(&fake, "a") != 0) {
        return 3;
    }

    if (hidden_left(&fake) != 0) {
        return 4;
    }

    return afp_fake_server_received(&fake, afpLogin) == 2 ? 0 : 5;
}

/*!
 * @brief A pair whose move the server carried out unanswered is finished in a
 *        new session with a new volume ID, the tail's reads built for it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_pair_done_in_a_new_session_is_finished(void)
{
    struct afp_fake_server fake;
    int rc = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpDisconnectOldSession;
    fake.refusal = kFPMiscErr;
    fake.volume_ids_by_session = 1;

    if (change_dropped(&fake, 1, DROPPED_RENAME, &rc) != 0) {
        return 1;
    }

    if (rc != -EIO) {
        return 2;
    }

    if (cnid_at(&fake, "b") != 60 || cnid_at(&fake, "a") != 0) {
        return 3;
    }

    if (hidden_left(&fake) != 0) {
        return 4;
    }

    /* The mount's login, the reconnect's, and the new session's */
    return afp_fake_server_received(&fake, afpLogin) == 3
           && fake.volume_id == 2 ? 0 : 5;
}

/*!
 * @brief A pair the server carried out unanswered over another client's file at
 *        the name is moved back after the reconnect, that file to its name
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_pair_over_another_file_is_moved_back(void)
{
    struct afp_fake_server fake;
    int rc = 0;
    memset(&fake, 0, sizeof(fake));

    if (change_dropped(&fake, 1, DROPPED_STALE, &rc) != 0) {
        return 1;
    }

    if (rc != -EIO) {
        return 2;
    }

    if (cnid_at(&fake, "a") != 60 || cnid_at(&fake, "b") != 62) {
        return 3;
    }

    return hidden_left(&fake) == 0 ? 0 : 4;
}

/*!
 * @brief A pair whose hide found no destination and whose move went unanswered
 *        moves the source back and leaves another's file at the hidden name
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_pair_after_a_refused_hide_moves_the_source_alone(void)
{
    struct afp_fake_server fake;
    int rc = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (change_dropped(&fake, 1, DROPPED_TAKEN, &rc) != 0) {
        return 1;
    }

    if (rc != -EIO) {
        ret = 2;
    } else if (cnid_at(&fake, "a") != 60 || cnid_at(&fake, "b") != 0) {
        ret = 3;
    } else if (hidden_left(&fake) != 1) {
        ret = 4;
    }

    if (ret != 0) {
        printf("# a %u, b %u, hidden names %u\n", cnid_at(&fake, "a"),
               cnid_at(&fake, "b"), hidden_left(&fake));
    }

    return ret;
}

/*!
 * @brief A pair whose hide alone the server carried out answers EIO, and
 *        after the reconnect its tail moves the hidden file back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_pair_in_part_is_moved_back(void)
{
    struct afp_fake_server fake;
    int rc = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    forget_log();

    if (change_dropped(&fake, 0, DROPPED_RENAME, &rc) != 0) {
        return 1;
    }

    if (rc != -EIO) {
        ret = 2;
    } else if (cnid_at(&fake, "a") != 60) {
        ret = 3;
    } else if (cnid_at(&fake, "b") != 61) {
        ret = 4;
    } else if (hidden_left(&fake) != 0) {
        ret = 5;
    }

    if (ret != 0) {
        printf("# moves %u, reads %u, logins %u\n",
               afp_fake_server_received(&fake, afpMoveAndRename),
               afp_fake_server_received(&fake, afpGetFileDirParms),
               afp_fake_server_received(&fake, afpLogin));
        show_log();
    }

    return ret;
}

/*!
 * @brief A folder replace whose delete's refusal a connection's end lost sends
 *        the delete again, and its refusal moves both folders back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_folder_delete_is_sent_again(void)
{
    struct afp_fake_server fake;
    int rc = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    for (uint8_t i = 0; i < 2; i++) {
        fake.refusals[i].command = afpDelete;
        fake.refusals[i].nth = i;
        fake.refusals[i].code = kFPDirNotEmpty;
    }

    if (change_dropped(&fake, 0, DROPPED_FOLDER_DELETE, &rc) != 0) {
        return 1;
    }

    if (rc != -ENOTEMPTY) {
        ret = 2;
    } else if (cnid_at(&fake, "a") != 60 || cnid_at(&fake, "b") != 61
               || hidden_left(&fake) != 0) {
        ret = 3;
    } else if (afp_fake_server_received(&fake, afpLogin) != 2) {
        ret = 4;
    }

    if (ret != 0) {
        printf("# answer %d, a %u, b %u, hidden names %u\n", rc,
               cnid_at(&fake, "a"), cnid_at(&fake, "b"), hidden_left(&fake));
    }

    return ret;
}

/*!
 * @brief A folder replace whose first move back went unanswered answers EIO,
 *        and after the reconnect its tail puts both folders back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_folder_move_back_is_finished(void)
{
    /* The delete refused for entries, the move back then done; or the move
     * and its move back refused */
    static const uint8_t refused[2] = { afpDelete, afpMoveAndRename };
    static const uint8_t first[2] = { 0, 1 };
    static const int32_t codes[2] = { kFPDirNotEmpty, kFPAccessDenied };
    int ret = 0;

    for (int i = 0; i < 2; i++) {
        struct afp_fake_server fake;
        int rc = 0;
        memset(&fake, 0, sizeof(fake));

        for (uint8_t r = 0; r < 2; r++) {
            fake.refusals[r].command = refused[i];
            fake.refusals[r].nth = first[i] + r;
            fake.refusals[r].code = codes[i];
        }

        /* The hide is move 0, the move 1, the first move back 2. */
        if (change_dropped(&fake, 2, DROPPED_FOLDER, &rc) != 0) {
            return 1;
        }

        if (rc != -EIO || cnid_at(&fake, "a") != 60
                || cnid_at(&fake, "b") != 61 || hidden_left(&fake) != 0
                || afp_fake_server_received(&fake, afpLogin) != 2) {
            printf("# case %d: answer %d, a %u, b %u, hidden names %u\n", i,
                   rc, cnid_at(&fake, "a"), cnid_at(&fake, "b"),
                   hidden_left(&fake));
            ret = ret ? ret : 2 + i;
        }
    }

    return ret;
}

/*!
 * @brief Start the table's server with a and b cached, and resolve both names
 *
 * @param[in,out] fake  the fake server, zeroed, its refusals set
 * @param[out]    a     receives a's directory and names
 * @param[out]    b     receives b's
 * @returns 0, or -1 where the start or a resolve fails
 */
static int swap_start(struct afp_fake_server *fake, struct ml_target *a,
                      struct ml_target *b)
{
    put_object(fake, 0, "a", 60, 0);
    put_object(fake, 1, "b", 61, 0);

    if (change_start(fake) != 0) {
        return -1;
    }

    cache_object(&fake->volume, "a", 60, 0, 0);
    cache_object(&fake->volume, "b", 61, 0, 0);

    if (ml_resolve(&fake->volume, "/a", a) != 0
            || ml_resolve(&fake->volume, "/b", b) != 0) {
        afp_fake_server_stop(fake);
        return -1;
    }

    return 0;
}

/*!
 * @brief Swap two names and run the swap's tail
 *
 * @param[in,out] volume  the volume
 * @param[in]     a       the first name
 * @param[in]     b       the second
 * @returns ml_swap_at()'s answer
 */
static int swap_names(struct afp_volume *volume, const struct ml_target *a,
                      const struct ml_target *b)
{
    struct ml_tail tail;
    int rc = ml_swap_at(volume, a, b, &tail);
    ml_tail_run(&tail);
    return rc;
}

/*!
 * @brief A swap's three moves take each node ID to the other name in the cache
 *        and the forks; a name with no object moves nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_swap_moves_both_node_ids(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct ml_target a;
    struct ml_target b;
    struct ml_target none;
    unsigned int moves;
    int followed;
    int cached;
    int missing;
    int rc;
    memset(&fake, 0, sizeof(fake));

    if (swap_start(&fake, &a, &b) != 0) {
        return 1;
    }

    if (ml_resolve(&fake.volume, "/none", &none) != 0
            || ml_open(&fake.volume, "/a", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    moves = afp_fake_server_count(&fake, afpMoveAndRename);
    rc = swap_names(&fake.volume, &a, &b);
    moves = afp_fake_server_count(&fake, afpMoveAndRename) - moves;
    pthread_mutex_lock(&fake.volume.open_forks_mutex);
    followed = strcmp(fp->name, "b") == 0 && fp->cnid == 60;
    pthread_mutex_unlock(&fake.volume.open_forks_mutex);
    cached = dir_cache_node_id(&fake.volume, AFP_ROOT_DID, "a") == 61
             && dir_cache_node_id(&fake.volume, AFP_ROOT_DID, "b") == 60;
    missing = swap_names(&fake.volume, &a, &none);
    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);

    if (rc != 0 || moves != 3) {
        return 3;
    }

    if (!followed) {
        return 4;
    }

    if (!cached) {
        return 5;
    }

    if (missing != -ENOENT
            || afp_fake_server_received(&fake, afpMoveAndRename) != 3) {
        return 6;
    }

    return cnid_at(&fake, "a") == 61 && cnid_at(&fake, "b") == 60
           && hidden_left(&fake) == 0 ? 0 : 7;
}

/*!
 * @brief A swap whose second or third move is refused moves the moves done
 *        back in reverse and answers the refusal
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_swap_moves_back(void)
{
    for (uint8_t nth = 1; nth <= 2; nth++) {
        struct afp_fake_server fake;
        struct ml_target a;
        struct ml_target b;
        int ret = 0;
        int rc;
        memset(&fake, 0, sizeof(fake));
        fake.refusals[0].command = afpMoveAndRename;
        fake.refusals[0].nth = nth;
        fake.refusals[0].code = kFPObjectLocked;

        if (swap_start(&fake, &a, &b) != 0) {
            return 1;
        }

        rc = swap_names(&fake.volume, &a, &b);
        afp_fake_server_stop(&fake);

        if (rc != -EACCES) {
            ret = 2;
        } else if (afp_fake_server_received(&fake, afpMoveAndRename)
                   != 3U + nth) {
            /* The three moves, then one back for each move done */
            ret = 3;
        } else if (cnid_at(&fake, "a") != 60 || cnid_at(&fake, "b") != 61
                   || hidden_left(&fake) != 0) {
            ret = 4;
        }

        if (ret != 0) {
            printf("# move %u refused: answer %d, moves %u\n", nth, rc,
                   afp_fake_server_received(&fake, afpMoveAndRename));
            return ret;
        }
    }

    return 0;
}

/*!
 * @brief On a server that may run requests at once, a swap whose first move is
 *        refused answers it, and one at a taken hidden name takes the next
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_swap_in_sequence_meets_a_refusal(void)
{
    static const int32_t codes[2] = { kFPObjectLocked, kFPObjectExists };

    for (unsigned int i = 0; i < 2; i++) {
        struct afp_fake_server fake;
        struct ml_target a;
        struct ml_target b;
        int rc;
        memset(&fake, 0, sizeof(fake));
        fake.refusals[0].command = afpMoveAndRename;
        fake.refusals[0].code = codes[i];

        if (swap_start(&fake, &a, &b) != 0) {
            return 1;
        }

        fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;
        rc = swap_names(&fake.volume, &a, &b);
        afp_fake_server_stop(&fake);

        if (afp_fake_server_received(&fake, afpGetFileDirParms) != 0) {
            return 2;
        }

        /* The refused move alone; or it, then the next name's three */
        if (i == 0 ? rc != -EACCES
                || afp_fake_server_received(&fake, afpMoveAndRename) != 1
                : rc != 0
                || afp_fake_server_received(&fake, afpMoveAndRename) != 4) {
            printf("# move refused with %d: answer %d, moves %u\n", codes[i],
                   rc, afp_fake_server_received(&fake, afpMoveAndRename));
            return 3;
        }
    }

    return 0;
}

/*!
 * @brief A swap ended after two moves, the second unanswered, answers EIO, and
 *        its tail moves both back in reverse after the reconnect
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_swap_in_part_is_moved_back(void)
{
    struct afp_fake_server fake;
    int rc = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    forget_log();

    if (change_dropped(&fake, 1, DROPPED_SWAP, &rc) != 0) {
        return 1;
    }

    if (rc != -EIO) {
        ret = 2;
    } else if (cnid_at(&fake, "a") != 60 || cnid_at(&fake, "b") != 61) {
        ret = 3;
    } else if (hidden_left(&fake) != 0) {
        ret = 4;
    } else if (afp_fake_server_received(&fake, afpLogin) != 2) {
        ret = 5;
    }

    if (ret != 0) {
        printf("# moves %u, reads %u, logins %u\n",
               afp_fake_server_received(&fake, afpMoveAndRename),
               afp_fake_server_received(&fake, afpGetFileDirParms),
               afp_fake_server_received(&fake, afpLogin));
        show_log();
    }

    return ret;
}

/*!
 * @brief A swap ended after its three moves, the third unanswered, answers EIO,
 *        and after the reconnect its tail finds it done
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ended_swap_done_is_finished(void)
{
    struct afp_fake_server fake;
    int rc = 0;
    memset(&fake, 0, sizeof(fake));

    if (change_dropped(&fake, 2, DROPPED_SWAP, &rc) != 0) {
        return 1;
    }

    if (rc != -EIO) {
        return 2;
    }

    if (cnid_at(&fake, "a") != 61 || cnid_at(&fake, "b") != 60
            || hidden_left(&fake) != 0) {
        return 3;
    }

    return afp_fake_server_received(&fake, afpMoveAndRename) == 3
           && afp_fake_server_received(&fake, afpLogin) == 2 ? 0 : 4;
}

/*!
 * @brief Run the changes' cases as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    afpc_set_test_point(test_points);
    TEST_int(init_uams(), 0, "the login methods are registered");
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_rename_over_a_closed_file(), 0,
             "a rename over a closed file sends the hide, the move and the "
             "hidden name's read, then the hidden file's delete");
    TEST_int(utest_rename_over_an_open_file(), 0,
             "a rename over an open file deletes nothing, and the fork's "
             "close deletes the hidden file");
    TEST_int(utest_refused_hidden_delete_leaves_the_hidden_file(), 0,
             "a rename whose hidden file's delete is refused answers 0 and "
             "leaves the hidden file, logged");
    TEST_int(utest_hide_takes_the_next_hidden_name(), 0,
             "a taken hidden name takes the next, and ten answer EBUSY");
    TEST_int(utest_hidden_name_holding_a_folder_moves_back(), 0,
             "a folder at the hidden name moves back with the source, and "
             "the rename answers EISDIR");
    TEST_int(utest_refused_move_moves_the_hidden_file_back(), 0,
             "a move refused after the hide moves the hidden file back, its "
             "fork unmarked");
    TEST_int(utest_refused_move_and_move_back_leave_the_hidden_file(), 0,
             "a move and its move back refused at a name another client took "
             "leave the hidden file, logged, and answer EIO");
    TEST_int(utest_inhibited_destination_sends_nothing(), 0,
             "a destination that inhibits its delete or rename sends nothing");
    TEST_int(utest_folder_cached_as_a_file_renamed_over_a_file(), 0,
             "a folder the cache holds as a file, renamed over a file, "
             "answers ENOTDIR and keeps both");
    TEST_int(utest_refused_folder_replace_keeps_both(), 0,
             "a folder replace whose move is refused, or whose hidden folder "
             "has entries or inhibits its delete, keeps both folders and the "
             "destination's node ID");
    TEST_int(utest_folder_onto_its_parent_is_not_empty(), 0,
             "a folder renamed onto its own parent answers ENOTEMPTY with "
             "nothing sent");
    TEST_int(utest_unlink_of_an_open_file_hides_it(), 0,
             "an unlink of an open file hides it until the fork's close");
    TEST_int(utest_unlinked_open_file_reports_no_link(), 0,
             "an open file this mount unlinked reports no link through its "
             "handle");
    TEST_int(utest_unlinked_open_file_has_no_link_past_a_new_session(), 0,
             "an open file this mount unlinked reports no link after a new "
             "session forgets its fork, and goes at its close");
    TEST_int(utest_open_file_at_anothers_hidden_name_keeps_its_link(), 0,
             "a file at another client's hidden name, opened here, keeps its "
             "link through its handle as by its node ID");
    TEST_int(utest_change_after_a_rotation_with_no_record(), 0,
             "a time set by node ID after another client's rotation, no "
             "record of the file, sets the open file's by the fallback");
    TEST_int(utest_change_after_a_rotation_takes_the_new_record(), 0,
             "a time set by node ID after another client's rotation goes by "
             "the record a lookup stored since, not the fork's name");
    TEST_int(utest_change_after_a_rotation_past_its_record(), 0,
             "a time set by node ID after another client's rotation, the "
             "record lapsed, sets the open file's by the fallback");
    TEST_int(utest_unlink_of_a_closed_file_deletes_it(), 0,
             "an unlink of a closed file is FPDelete alone");
    TEST_int(utest_unlink_of_an_inhibited_open_file(), 0,
             "an unlink of an open file that inhibits its rename answers "
             "EPERM, nothing sent");
    TEST_int(utest_unlink_of_a_file_inhibited_since_its_record(), 0,
             "an unlink of an open file delete-inhibited since its record "
             "moves it back and answers EPERM");
    TEST_int(utest_free_name_move_that_met_an_object(), 0,
             "a free name's move that met an object answers EINVAL for "
             "none, and hides a file");
    TEST_int(utest_open_by_node_lists_its_record_first(), 0,
             "an open by node ID lists its record before its send, the lock "
             "free while it is out");
    TEST_int(utest_folder_attribute_by_node_asks_once(), 0,
             "a folder's attribute by node ID, its length then its value, "
             "takes one FPGetExtAttr");
    TEST_int(utest_root_getattr_stores_its_record(), 0,
             "a getattr of the root with no record stores its record, which "
             "answers the next");
    TEST_int(utest_folder_cached_as_a_file_on_a_server_out_of_order(), 0,
             "and so on a server that may run requests at once: the "
             "destination's read waits for the move");
    TEST_int(utest_two_open_files_answer_by_their_own_forks(), 0,
             "two open files, each on its own fork, answer a getattr by "
             "node ID each by its own fork");
    TEST_int(utest_unlink_waits_for_a_listed_open(), 0,
             "an unlink beside an open listed and not yet sent waits for it, "
             "then hides the file, whose fork reads");
    TEST_int(utest_close_between_the_hide_test_and_the_move(), 0,
             "a last close between an unlink's test and its hide leaves no "
             "hidden file");
    TEST_int(utest_open_of_a_replaced_node_before_its_delete(), 0,
             "an open of a replaced node ID before its hidden file's delete "
             "opens no fork of the hidden file");
    TEST_int(utest_unlink_of_a_link_beside_its_readlink(), 0,
             "an unlink of a link a readlink holds hides it, and the "
             "readlink's close deletes it");
    TEST_int(utest_open_listed_before_a_new_session(), 0,
             "an open listed before a connection's end whose reconnect "
             "starts a new session is never sent and answers EIO");
    TEST_int(utest_overtaken_open_keeps_the_hidden_file(), 0,
             "an open by node ID a rename overtook leaves the hidden file to "
             "its fork and marks no fork of the new file");
    TEST_int(utest_truncating_open_by_node_meets_another_file(0, 0), 0,
             "an open by node ID with O_TRUNC at a name another file holds "
             "truncates only the file, at its new name");
    TEST_int(utest_truncating_open_by_node_meets_another_file(1, 0), 0,
             "and so on AFP 2.2, whose open reads the name's node ID first");
    TEST_int(utest_truncating_open_by_node_meets_another_file(0,
                                                              kFPObjectTypeErr),
             0, "and so where the number's read is refused, as Netatalk 3.1 "
             "refuses it, and FPResolveID finds the file");
    TEST_int(utest_truncate_by_node_meets_another_file(), 0,
             "a truncate by node ID at a name another file holds truncates "
             "only the file, at its new name");
    TEST_int(utest_parent_of_a_folder_by_its_own_id(), 0,
             "a folder's record by its own ID answers its parent, not "
             "itself");
    TEST_int(utest_reply_by_own_id_keeps_the_names_life(), 0,
             "a reply by a folder's own ID leaves its name's identity to "
             "lapse at its own time");
    TEST_int(utest_rename_to_another_case(), 0,
             "a rename to another case of the name, on a volume that folds "
             "case, is the move alone");
    TEST_int(utest_unlink_forgets_the_other_spelling(1), 0,
             "an unlink through one spelling, on a volume that folds case, "
             "forgets the other spelling's record");
    TEST_int(utest_unlink_forgets_the_other_spelling(0), 0,
             "and so where the cache held the other spelling's alone");
    TEST_int(utest_copy_onto_a_file_open_under_another_spelling(), 0,
             "a server copy onto a file open under another spelling goes "
             "through the client");
    TEST_int(utest_read_flushes_the_other_spellings_fork(), 0,
             "a read on an Apple server flushes the file's written fork under "
             "another spelling");
    TEST_int(utest_resource_fork_by_node_meets_another_file(), 0,
             "a resource fork's removal by node ID at a name another file "
             "holds empties only the file's, at its new name");
    TEST_int(utest_resource_fork_by_node_meets_an_empty_file(), 0,
             "a resource fork's removal by node ID at a name a file with "
             "empty forks holds empties only the file's, at its new name");
    TEST_int(utest_resource_open_by_node_takes_a_lapsed_record(), 0,
             "a resource pseudo-file's open by node ID goes at its lapsed "
             "record's address with no read of the number");
    TEST_int(utest_ended_pair_done_is_finished(), 0,
             "a pair the server did unanswered is finished after the "
             "reconnect, its hidden file deleted");
    TEST_int(utest_ended_pair_done_in_a_new_session_is_finished(), 0,
             "and so across a new session with a new volume ID, the tail's "
             "reads built for it");
    TEST_int(utest_ended_pair_over_another_file_is_moved_back(), 0,
             "a pair the server did unanswered over another client's file "
             "at the name is moved back, that file to its name");
    TEST_int(utest_ended_pair_after_a_refused_hide_moves_the_source_alone(), 0,
             "a pair whose hide is refused and whose move goes unanswered "
             "moves the source back and nothing from the hidden name");
    TEST_int(utest_ended_pair_in_part_is_moved_back(), 0,
             "a pair the server did in part is moved back after the "
             "reconnect");
    TEST_int(utest_ended_folder_delete_is_sent_again(), 0,
             "a folder replace whose delete's refusal a connection's end lost "
             "sends it again, and answers ENOTEMPTY with both folders back");
    TEST_int(utest_ended_folder_move_back_is_finished(), 0,
             "a folder replace whose move back a connection's end left "
             "unanswered answers EIO, and its tail puts both folders back");
    TEST_int(utest_copy_by_exchange_keeps_the_node_id(), 0,
             "a server copy by exchange keeps the destination's node ID, the "
             "exchange naming the destination first and the tail deleting "
             "the hidden file");
    TEST_int(utest_refused_copy_or_exchange_goes_through_the_client(), 0,
             "a refused copy or exchange leaves no hidden file and copies "
             "through the client");
    TEST_int(utest_refused_swap_back_answers_eio(), 0,
             "a copy whose taken hidden name's file the exchange swapped in "
             "answers EIO where the swap back is refused");
    TEST_int(utest_ended_copy_answers_eio(0), 0,
             "a copy whose exchange a connection's end left unanswered "
             "reopens the handle's fork and forgets the destination's record "
             "before its answer, and its tail deletes the hidden file");
    TEST_int(utest_ended_copy_answers_eio(1), 0,
             "a copy that met a taken hidden name, its exchange done and "
             "unanswered, answers EIO with no fork and deletes nothing");
    TEST_int(utest_ended_copy_answers_eio(2), 0,
             "and so where that exchange is refused, the taken name keeping "
             "its file");
    TEST_int(utest_swap_moves_both_node_ids(), 0,
             "a swap sends three moves, and each node ID follows its object "
             "in the cache and the forks");
    TEST_int(utest_refused_swap_moves_back(), 0,
             "a swap whose second or third move is refused moves the moves "
             "done back in reverse");
    TEST_int(utest_swap_in_sequence_meets_a_refusal(), 0,
             "a swap in sequence whose first move is refused answers it, and "
             "one that meets a taken hidden name takes the next");
    TEST_int(utest_ended_swap_in_part_is_moved_back(), 0,
             "a swap the server did in part is moved back after the "
             "reconnect");
    TEST_int(utest_ended_swap_done_is_finished(), 0,
             "a swap the server finished unanswered is finished after the "
             "reconnect");
    return test_tap_finish();
}
