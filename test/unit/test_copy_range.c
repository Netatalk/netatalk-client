/*
 * test_copy_range.c: the limit of a copy through the client, and the target
 * a copy on the server leaves, against the fake AFP server
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of ml_copy_range_within()'s limit and of a copy on the
 *        server, against the fake AFP server
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/forklist.h"
#include "lib/lowlevel.h"
#include "lib/midlevel.h"
#include "ring_helpers.h"
#include "tap.h"

/* A source the server copies, at the offload's lower limit */
#define SOURCE_DATA (8U * 1024U * 1024U)

/*!
 * @brief Swallow a log message
 */
static void discard_log(void *priv, enum logtypes logtype, int loglevel,
                        const char *message)
{
    (void) priv;
    (void) logtype;
    (void) loglevel;
    (void) message;
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = discard_log,
};

/*!
 * @brief Count the requests of one command the fake server received
 *
 * @param[in] fake     the fake server, stopped
 * @param[in] command  the AFP command
 * @returns how many of the recorded requests are command
 */
static unsigned int count_commands(const struct afp_fake_server *fake,
                                   uint8_t command)
{
    unsigned int count = 0;

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        if (fake->commands[i] == command) {
            count++;
        }
    }

    return count;
}

/*!
 * @brief Close an open fork and free its record
 *
 * @param[in]     fake  the fake server, running
 * @param[in,out] fp    the record, or NULL
 */
static void release_fork(struct afp_fake_server *fake, struct afp_file_info *fp)
{
    if (fp) {
        ml_close(&fake->volume, fp);
        fork_record_put(fp);
    }
}

/*!
 * @brief Start a fake server that copies files; open a source, create a target
 *
 * @param[in,out] fake  the fake server, zeroed with its other fields set
 * @param[in]     type  the server's type
 * @param[out]    in    receives the source's fork
 * @param[out]    out   receives the target's fork
 */
static void open_pair(struct afp_fake_server *fake, enum afpc_server_type type,
                      struct afp_file_info **in, struct afp_file_info **out)
{
    fake->file_params = 1;
    fake->params_cnid = 7;
    /* The source and the target are two files, of two node IDs. */
    fake->cnid_by_name = 1;
    fake->data_length = SOURCE_DATA;
    CHECK(afp_fake_server_start(fake) == 0);
    fake->server->server_type = type;
    fake->server->flags = kSupportsCopyfile;
    *in = NULL;
    *out = NULL;
    CHECK(ml_open(&fake->volume, "/source", O_RDONLY, in) == 0);
    CHECK(ml_open(&fake->volume, "/target", O_WRONLY | O_CREAT, out) == 0);
    /* The copy reads the source's parameters, then the target's, which a
     * new file has empty; the fake reports one length for every open. */
    fake->params_empty = (uint16_t)(1U << (fake->params_answers + 1));
    (*out)->size = 0;
}

/*!
 * @brief Give a volume Unix privileges the copy's checks pass
 *
 * @param[in,out] fake  the fake server, zeroed and not started
 */
static void with_privileges(struct afp_fake_server *fake)
{
    fake->volume.extra_flags |= VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake->params_access = kUserIsOwner | kUserCanRead | kUserCanWrite;
}

/* A copy on a thread of its own, for a case that holds one of its requests */
struct copy_call {
    struct afp_volume *volume;
    struct afp_file_info *in;
    struct afp_file_info *out;
    ssize_t result;
    pthread_t thread;
};

/*!
 * @brief Copy a whole source on the server, as a struct copy_call names
 *
 * @param[in,out] arg  the call, whose result receives the copy's
 * @returns NULL
 */
static void *copy_apart(void *arg)
{
    struct copy_call *c = arg;
    c->result = ml_copy_range_within(c->volume, c->in, 0, c->out, 0,
                                     SOURCE_DATA, SIZE_MAX);
    return NULL;
}

/*!
 * @brief A copy's requests that go together: the held one and those behind it
 *
 * @param[in] held      the held request's command
 * @param[in] type      the server's type
 * @param[in] together  the requests out while the held one waits
 */
static void utest_copy_requests_go_together(uint8_t held,
                                            enum afpc_server_type type,
                                            unsigned int together)
{
    struct afp_fake_server fake;
    struct copy_call c;
    memset(&fake, 0, sizeof(fake));
    memset(&c, 0, sizeof(c));
    fake.hold = held;
    open_pair(&fake, type, &c.in, &c.out);
    c.volume = &fake.volume;
    CHECK(pthread_create(&c.thread, NULL, copy_apart, &c) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    ring_await_out(fake.server, together);
    afp_fake_server_release(&fake);
    pthread_join(c.thread, NULL);
    CHECK(c.result == (ssize_t) SOURCE_DATA);
    release_fork(&fake, c.in);
    release_fork(&fake, c.out);
    afp_fake_server_stop(&fake);
}

/*!
 * @brief On Netatalk a refused close still sends the delete and the copy, and
 *        a refused copy goes through the client, as after a close that passed
 *
 * @param[in] copy_refused  whether the server refuses the copy too
 */
static void utest_a_refused_close_sends_the_copy(int copy_refused)
{
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    ssize_t copied;
    memset(&fake, 0, sizeof(fake));
    fake.read_file = 1;
    fake.refusals[0].command = afpCloseFork;
    fake.refusals[0].code = kFPParamErr;
    fake.refusals[1].command = copy_refused ? afpCopyFile : 0;
    fake.refusals[1].code = kFPDiskFull;
    open_pair(&fake, AFPC_SERVER_TYPE_NETATALK, &in, &out);
    fake.server->quantum = 1024;
    copied = ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                                  SIZE_MAX);
    CHECK(copy_refused ? copied > 0 : copied == (ssize_t) SOURCE_DATA);
    CHECK(out->forkid != 0);
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpDelete) == 1
          && count_commands(&fake, afpCopyFile) == 1);
}

/*!
 * @brief The order of a copy's requests: on Netatalk the set before the reopen
 *
 * @param[in] type  the server's type
 */
static void utest_copy_requests_in_their_order(enum afpc_server_type type)
{
    static const uint8_t in_order[] = {
        afpGetFileDirParms, afpGetFileDirParms, afpCloseFork, afpDelete,
        afpCopyFile, afpSetFileDirParms, afpOpenFork,
    };
    static const uint8_t one_by_one[] = {
        afpGetFileDirParms, afpGetFileDirParms, afpCloseFork, afpDelete,
        afpCopyFile, afpOpenFork, afpSetFileDirParms,
    };
    const uint8_t *expected = type == AFPC_SERVER_TYPE_NETATALK ? in_order
                              : one_by_one;
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    unsigned int first;
    memset(&fake, 0, sizeof(fake));
    open_pair(&fake, type, &in, &out);
    pthread_mutex_lock(&fake.lock);
    first = fake.ncommands;
    pthread_mutex_unlock(&fake.lock);
    CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                               SIZE_MAX) == (ssize_t) SOURCE_DATA);
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(fake.ncommands >= first + sizeof(in_order));
    CHECK(memcmp(fake.commands + first, expected, sizeof(in_order)) == 0);
    CHECK(count_commands(&fake, afpSetFileDirParms) == 1);
}

/*!
 * @brief A copy made takes its reopen's node ID, the mode and the copy's date
 */
static void utest_copy_made_takes_its_own_node_id(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    uint32_t target;
    memset(&fake, 0, sizeof(fake));
    with_privileges(&fake);
    /* The source's open, the target's, then the copy's reopen */
    fake.open_moved = 3;
    open_pair(&fake, AFPC_SERVER_TYPE_NETATALK, &in, &out);
    target = out->cnid;
    CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                               SIZE_MAX) == (ssize_t) SOURCE_DATA);
    CHECK(out->cnid == target + 100);
    CHECK(fake.set_bitmap == (kFPUnixPrivsBit | kFPModDateBit));
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
}

/*!
 * @brief A refused copy goes through the client, into the target or a new file
 *
 * @param[in] delete_refused  whether the server refuses the delete too
 * @param[in] type            the server's type
 */
static void utest_client_copies_after_a_refusal(int delete_refused,
                                                enum afpc_server_type type)
{
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    memset(&fake, 0, sizeof(fake));
    with_privileges(&fake);
    fake.read_file = 1;
    fake.refusals[0].command = afpCopyFile;
    fake.refusals[0].code = delete_refused ? kFPObjectExists : kFPDiskFull;
    fake.refusals[1].command = delete_refused ? afpDelete : 0;
    fake.refusals[1].code = kFPAccessDenied;
    /* The target's own create is the first. */
    fake.refusals[2].command = delete_refused ? afpCreateFile : 0;
    fake.refusals[2].nth = 1;
    fake.refusals[2].code = kFPObjectExists;
    open_pair(&fake, type, &in, &out);
    fake.server->quantum = 1024;
    CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                               SIZE_MAX) > 0);
    CHECK(out->forkid != 0);
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpCopyFile)
          == (delete_refused && type != AFPC_SERVER_TYPE_NETATALK ? 0U : 1U));
    CHECK(count_commands(&fake, afpSetFileDirParms)
          == (delete_refused ? 0U : 1U));
    CHECK(delete_refused || fake.set_bitmap == kFPUnixPrivsBit);
}

/*!
 * @brief A copy made after a delete that found no file is the name's file
 */
static void utest_copy_made_after_a_refused_delete(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    memset(&fake, 0, sizeof(fake));
    with_privileges(&fake);
    fake.refusals[0].command = afpDelete;
    fake.refusals[0].code = kFPObjectNotFound;
    open_pair(&fake, AFPC_SERVER_TYPE_NETATALK, &in, &out);
    CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                               SIZE_MAX) == (ssize_t) SOURCE_DATA);
    CHECK(out->forkid != 0);
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpCopyFile) == 1);
    CHECK(count_commands(&fake, afpCreateFile) == 1);
    CHECK(fake.set_bitmap == (kFPUnixPrivsBit | kFPModDateBit));
}

/*!
 * @brief A copy whose reopen is refused access gives way to a new empty file
 */
static void utest_refused_reopen_gives_way_to_a_new_file(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    memset(&fake, 0, sizeof(fake));
    with_privileges(&fake);
    fake.read_file = 1;
    /* The source's open and the target's are answered. */
    fake.refusals[0].command = afpOpenFork;
    fake.refusals[0].nth = 2;
    fake.refusals[0].code = kFPAccessDenied;
    open_pair(&fake, AFPC_SERVER_TYPE_NETATALK, &in, &out);
    fake.server->quantum = 1024;
    CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                               SIZE_MAX) > 0);
    CHECK(out->forkid != 0);
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpDelete) == 2);
    CHECK(count_commands(&fake, afpSetFileDirParms) == 2);
    CHECK(fake.set_bitmap == kFPUnixPrivsBit);
}

/*!
 * @brief A copy whose fallback finds another file at the name loses its fork
 */
static void utest_another_file_found_loses_the_fork(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    memset(&fake, 0, sizeof(fake));
    fake.refusals[0].command = afpCopyFile;
    fake.refusals[0].code = kFPObjectExists;
    fake.refusals[1].command = afpDelete;
    fake.refusals[1].code = kFPAccessDenied;
    fake.refusals[2].command = afpCreateFile;
    fake.refusals[2].nth = 1;
    fake.refusals[2].code = kFPObjectExists;
    /* The source's open, the target's, then the fallback's */
    fake.open_moved = 3;
    open_pair(&fake, AFPC_SERVER_TYPE_NETATALK, &in, &out);
    CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                               SIZE_MAX) == -EIO);
    CHECK(out->forkid == 0);
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
}

/*!
 * @brief A copy made whose set the server refuses is reopened and kept
 */
static void utest_copy_with_a_refused_set_is_kept(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    memset(&fake, 0, sizeof(fake));
    fake.refusals[0].command = afpSetFileDirParms;
    fake.refusals[0].code = kFPAccessDenied;
    open_pair(&fake, AFPC_SERVER_TYPE_NETATALK, &in, &out);
    CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                               SIZE_MAX) == (ssize_t) SOURCE_DATA);
    CHECK(out->forkid != 0);
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpSetFileDirParms) == 1);
}

/*!
 * @brief A copy whose reopen a deny conflict refuses loses its fork
 */
static void utest_copy_whose_reopen_conflicts_loses_its_fork(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    memset(&fake, 0, sizeof(fake));
    /* The source's open and the target's are answered. */
    fake.refusals[0].command = afpOpenFork;
    fake.refusals[0].nth = 2;
    fake.refusals[0].code = kFPDenyConflict;
    open_pair(&fake, AFPC_SERVER_TYPE_NETATALK, &in, &out);
    CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                               SIZE_MAX) == -EIO);
    CHECK(out->forkid == 0);
    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpSetFileDirParms) == 1);
}

/*!
 * @brief Run the copy checks as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    struct afp_fake_server fake;
    struct afp_file_info *in = NULL;
    struct afp_file_info *out = NULL;
    test_tap_init(argc, argv);
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    CHECK(afp_main_quick_startup(NULL) == 0);
    /* A copy through the client moves at most the caller's limit, to the
     * byte, and without one, sixteen quanta of a longer source. */
    memset(&fake, 0, sizeof(fake));
    fake.read_file = 1;
    fake.data_length = 32U * 1024U;
    CHECK(afp_fake_server_start(&fake) == 0);
    fake.server->quantum = 1024;
    CHECK(ml_open(&fake.volume, "/source", O_RDONLY, &in) == 0);
    CHECK(ml_open(&fake.volume, "/target", O_WRONLY, &out) == 0);

    if (in && out) {
        CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, 32U * 1024U,
                                   1500) == 1500);
        CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, 32U * 1024U,
                                   SIZE_MAX) == 16 * 1024);
    }

    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    /* A copy on the server reopens its new target with the deny mode the
     * target opened with, whatever the thread's mode at the copy. */
    in = NULL;
    out = NULL;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.data_length = SOURCE_DATA;
    CHECK(afp_fake_server_start(&fake) == 0);
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.server->flags = kSupportsCopyfile;
    CHECK(ml_open(&fake.volume, "/source", O_RDONLY, &in) == 0);
    ll_set_thread_deny_write(1);
    CHECK(ml_open(&fake.volume, "/target", O_WRONLY | O_CREAT, &out) == 0);
    ll_set_thread_deny_write(0);
    /* The copy reads the source's parameters, then the target's, which a
     * new file has empty. */
    fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));

    if (in && out) {
        /* The fake reports one length for every open; a new file's is 0. */
        out->size = 0;
        (void) ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                                    SIZE_MAX);
    }

    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpCopyFile) == 1);
    CHECK(count_commands(&fake, afpOpenFork) == 3);
    CHECK(afp_fake_server_open_access(&fake) & AFP_OPENFORK_DENYWRITE);
    /* On a volume with Unix privileges, a source its owner cannot write goes
     * through the client on an Apple server, whose copy may keep that mode,
     * and copies on Netatalk's. */
    static const struct {
        enum afpc_server_type type;
        unsigned int copies;
    } modes[] = {
        { AFPC_SERVER_TYPE_MACINTOSH, 0 },
        { AFPC_SERVER_TYPE_NETATALK, 1 },
    };

    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        in = NULL;
        out = NULL;
        memset(&fake, 0, sizeof(fake));
        fake.file_params = 1;
        fake.params_cnid = 7;
        fake.cnid_by_name = 1;
        fake.params_mode = 0100444;
        fake.params_access = kUserIsOwner | kUserCanRead | kUserCanWrite;
        fake.data_length = SOURCE_DATA;
        CHECK(afp_fake_server_start(&fake) == 0);
        fake.server->server_type = modes[i].type;
        fake.server->flags = kSupportsCopyfile;
        fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
        CHECK(ml_open(&fake.volume, "/source", O_RDONLY, &in) == 0);
        CHECK(ml_open(&fake.volume, "/target", O_WRONLY | O_CREAT, &out) == 0);
        fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));

        if (in && out) {
            out->size = 0;
            (void) ml_copy_range_within(&fake.volume, in, 0, out, 0,
                                        SOURCE_DATA, SIZE_MAX);
        }

        release_fork(&fake, in);
        release_fork(&fake, out);
        afp_fake_server_stop(&fake);
        CHECK(count_commands(&fake, afpCopyFile) == modes[i].copies);
    }

    /* A copy whose reopen the server refuses, as Netatalk 2 refuses one that
     * kept a read-only source's mode, goes: a new file takes its name, and
     * the client copies into it. */
    in = NULL;
    out = NULL;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.read_file = 1;
    fake.data_length = SOURCE_DATA;
    fake.refuse = afpOpenFork;
    fake.refusal = kFPLockErr;
    fake.refuse_skip = 2;
    CHECK(afp_fake_server_start(&fake) == 0);
    fake.server->quantum = 1024;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.server->flags = kSupportsCopyfile;
    CHECK(ml_open(&fake.volume, "/source", O_RDONLY, &in) == 0);
    CHECK(ml_open(&fake.volume, "/target", O_WRONLY | O_CREAT, &out) == 0);
    fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));

    if (in && out) {
        out->size = 0;
        CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0, SOURCE_DATA,
                                   SIZE_MAX) > 0);
        CHECK(out->forkid != 0);
    }

    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpCopyFile) == 1);
    CHECK(count_commands(&fake, afpDelete) == 2);
    CHECK(count_commands(&fake, afpOpenFork) == 4);
    /* A source a byte short of the offload's threshold copies through the
     * client, though the server could copy it. */
    in = NULL;
    out = NULL;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.read_file = 1;
    fake.data_length = SOURCE_DATA - 1;
    CHECK(afp_fake_server_start(&fake) == 0);
    fake.server->quantum = 1024;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.server->flags = kSupportsCopyfile;
    CHECK(ml_open(&fake.volume, "/source", O_RDONLY, &in) == 0);
    CHECK(ml_open(&fake.volume, "/target", O_WRONLY | O_CREAT, &out) == 0);
    fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));

    if (in && out) {
        out->size = 0;
        CHECK(ml_copy_range_within(&fake.volume, in, 0, out, 0,
                                   SOURCE_DATA - 1, SIZE_MAX) > 0);
    }

    release_fork(&fake, in);
    release_fork(&fake, out);
    afp_fake_server_stop(&fake);
    CHECK(count_commands(&fake, afpCopyFile) == 0);
    utest_copy_requests_go_together(afpGetFileDirParms,
                                    AFPC_SERVER_TYPE_NETATALK, 2);
    utest_copy_requests_go_together(afpGetFileDirParms,
                                    AFPC_SERVER_TYPE_UNKNOWN, 2);
    utest_copy_requests_go_together(afpCloseFork, AFPC_SERVER_TYPE_NETATALK,
                                    3);
    utest_copy_requests_go_together(afpDelete, AFPC_SERVER_TYPE_NETATALK, 2);
    utest_copy_requests_go_together(afpSetFileDirParms,
                                    AFPC_SERVER_TYPE_NETATALK, 2);
    utest_a_refused_close_sends_the_copy(0);
    utest_a_refused_close_sends_the_copy(1);
    utest_copy_requests_in_their_order(AFPC_SERVER_TYPE_NETATALK);
    utest_copy_requests_in_their_order(AFPC_SERVER_TYPE_UNKNOWN);
    utest_copy_made_takes_its_own_node_id();
    utest_client_copies_after_a_refusal(1, AFPC_SERVER_TYPE_NETATALK);
    utest_client_copies_after_a_refusal(1, AFPC_SERVER_TYPE_UNKNOWN);
    utest_client_copies_after_a_refusal(0, AFPC_SERVER_TYPE_NETATALK);
    utest_copy_made_after_a_refused_delete();
    utest_refused_reopen_gives_way_to_a_new_file();
    utest_another_file_found_loses_the_fork();
    utest_copy_with_a_refused_set_is_kept();
    utest_copy_whose_reopen_conflicts_loses_its_fork();
    return test_tap_finish();
}
