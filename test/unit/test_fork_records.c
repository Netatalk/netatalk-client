/*
    test_fork_records.c: open-fork records and symbolic links

    Copyright (C) 2026 Andy Lemin (andylemin)

    This program can be distributed under the terms of the GNU GPL.
    See the file COPYING.
*/

/*!
 * @file
 * @brief Unit tests of open-fork records and symbolic links
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "afp_fake_server.h"
#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/forklist.h"
#include "lib/midlevel.h"
#include "lib/resource.h"
#include "path_forms.h"
#include "tap.h"

/*!
 * @brief Swallow a log message
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  unused
 * @param[in] message   unused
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
 * @brief A truncation refused at open leaves no record listed
 *
 * The fork closes, and its record leaves the list before the open frees it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_truncation_at_open_unlists_its_record(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpSetForkParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = ml_open(&fake.volume, "/file", O_RDWR | O_TRUNC, &fp);
    afp_fake_server_stop(&fake);

    if (rc != -EACCES) {
        return 2;
    }

    if (fake.volume.open_forks != NULL) {
        return 3;
    }

    return fake.ncommands == 3 && fake.commands[2] == afpCloseFork ? 0 : 4;
}

/*!
 * @brief Whether a listed record names the link and holds the open's fork alone
 *
 * A change's test of the open forks finds the link by its folder and name.
 *
 * @param[in] fp  the record
 * @returns 1 when it does, 0 when not
 */
static int names_link_and_fork(const struct afp_file_info *fp)
{
    return fp->forkid == AFP_FAKE_SERVER_FORK && !fp->largelist_next
           && !fp->writable && !fp->dirty && !fp->resource
           && fp->did == AFP_ROOT_DID && strcmp(fp->basename, "link") == 0
           && fp->hidden_did == 0;
}

/*!
 * @brief A link's read lists a record naming the link and holding its fork
 *
 * It is listed while the read is in flight, whatever the stack held before.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_readlink_record_names_the_link(void)
{
    struct afp_fake_server fake;
    char target[64];
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.inspect = afpReadExt;
    fake.read_data = "target";

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    afp_fake_server_dirty_stack();
    rc = readlink_path(&fake.volume, "/link", target, sizeof(target));
    afp_fake_server_stop(&fake);

    if (rc != 0 || strcmp(target, "target") != 0) {
        return 2;
    }

    if (fake.inspected != 1) {
        return 3;
    }

    return names_link_and_fork(&fake.listed) ? 0 : 4;
}

/*!
 * @brief A link's creation lists a record naming the link and holding its fork
 *
 * It is listed while the link's target is written.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_symlink_record_names_the_link(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.inspect = afpWriteExt;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    afp_fake_server_dirty_stack();
    rc = symlink_path(&fake.volume, "target", "/link");
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    if (fake.inspected != 1) {
        return 3;
    }

    return names_link_and_fork(&fake.listed) ? 0 : 4;
}

/*!
 * @brief The record a resource fork's truncation lists is the open's
 *
 * The truncation opens the pseudo-file's resource fork as any open does,
 * so its record names the file and the fork.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_truncate_record_is_the_opens(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.inspect = afpSetForkParms;
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    afp_fake_server_dirty_stack();
    rc = appledouble_truncate(&fake.volume, "/.AppleDouble/file", 0);
    afp_fake_server_stop(&fake);

    if (rc != 1) {
        return 2;
    }

    if (fake.inspected != 1) {
        return 3;
    }

    return fake.listed.forkid == AFP_FAKE_SERVER_FORK
           && fake.listed.resource == AFP_META_RESOURCE
           && fake.listed.writable && !fake.listed.dirty
           && fake.listed.did == AFP_ROOT_DID
           && !fake.listed.largelist_next
           && strcmp(fake.listed.name, "file") == 0
           && strcmp(fake.listed.basename, "file") == 0 ? 0 : 4;
}

/*!
 * @brief Read a link from a fake server whose link target is data
 *
 * @param[in]  data    the target the server holds
 * @param[out] target  receives the target
 * @param[in]  size    capacity of target
 * @returns the call's result, or 1 when the server cannot start
 */
static int read_link(const char *data, char *target, size_t size)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.read_data = data;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = readlink_path(&fake.volume, "/link", target, size);
    afp_fake_server_stop(&fake);
    return rc;
}

/*!
 * @brief A link target filling the buffer is cut to fit it
 *
 * The cut leaves room for the terminator.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_target_filling_the_buffer_is_cut(void)
{
    char target[8];
    int rc = read_link("abcdefgh", target, sizeof(target));

    if (rc != 0) {
        return rc == 1 ? 1 : 2;
    }

    return strcmp(target, "abcdefg") == 0 ? 0 : 3;
}

/*!
 * @brief A link target whose precomposed form fits comes back whole
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_target_that_fits_precomposed_is_whole(void)
{
    char target[8];
    int rc = read_link("e\xCC\x81" "e\xCC\x81" "xy", target,
                       sizeof(target));

    if (rc != 0) {
        return rc == 1 ? 1 : 2;
    }

    return strcmp(target, "\xC3\xA9" "\xC3\xA9" "xy") == 0 ? 0 : 3;
}

/*!
 * @brief A UTF-8 target that fills the buffer loses the whole character the
 *        cut would split
 *
 * The supplementary character sends the target down the verbatim path,
 * which copies the bytes as they are.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_cut_target_keeps_whole_characters(void)
{
    char target[8];
    int rc = read_link("\360\237\223\201ab\303\251", target, sizeof(target));

    if (rc != 0) {
        return rc == 1 ? 1 : 2;
    }

    return strcmp(target, "\360\237\223\201ab") == 0 ? 0 : 3;
}

/*!
 * @brief A link target keeps its separators
 *
 * A colon in a name stays a colon.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_target_keeps_its_separators(void)
{
    char target[64];
    int rc = read_link("../a:b/c", target, sizeof(target));

    if (rc != 0) {
        return rc == 1 ? 1 : 2;
    }

    return strcmp(target, "../a:b/c") == 0 ? 0 : 3;
}

/*!
 * @brief A malformed sequence that takes a separator into its replacement
 *        leaves the target's colons as they convert
 *
 * "\xE9/x" decodes to one '*', so the target has one separator fewer than
 * the server holds, and none of them is paired with the wrong one.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_malformed_target_keeps_its_colons(void)
{
    char target[64];
    int rc = read_link("caf\xE9/x:y", target, sizeof(target));

    if (rc != 0) {
        return rc == 1 ? 1 : 2;
    }

    return strcmp(target, "caf*:y") == 0 ? 0 : 3;
}

/*!
 * @brief A link reads on a volume that refuses an open for writing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_link_reads_on_a_read_only_volume(void)
{
    struct afp_fake_server fake;
    char target[64];
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.read_only = 1;
    fake.read_data = "target";

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    rc = readlink_path(&fake.volume, "/link", target, sizeof(target));
    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return strcmp(target, "target") == 0 ? 0 : 3;
}

/*!
 * @brief Make a link on a fake server
 *
 * @param[in,out] fake  the server, which records the requests it took
 * @returns the call's result, or 1 when the server cannot start
 */
static int make_link(struct afp_fake_server *fake)
{
    int rc;

    if (afp_fake_server_start(fake) != 0) {
        return 1;
    }

    rc = symlink_path(&fake->volume, "../target", "/link");
    afp_fake_server_stop(fake);
    return rc;
}

/*!
 * @brief A link over a file fails and leaves the file
 *
 * The create is a soft one, and nothing follows it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_link_over_a_file_leaves_it(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.name_taken = 1;
    rc = make_link(&fake);

    if (rc != -EEXIST) {
        return rc == 1 ? 1 : 2;
    }

    return fake.ncommands == 1 ? 0 : 3;
}

/*!
 * @brief A link whose write is refused is deleted
 *
 * Its fork closes before the file its create made is deleted.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_write_deletes_the_link(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    rc = make_link(&fake);

    if (rc != -EACCES) {
        return rc == 1 ? 1 : 2;
    }

    if (fake.ncommands != 5) {
        return 3;
    }

    return fake.commands[3] == afpCloseFork && fake.commands[4] == afpDelete
           ? 0 : 4;
}

/*!
 * @brief A link whose Finder information is refused is deleted
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_finder_info_deletes_the_link(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpSetFileDirParms;
    rc = make_link(&fake);

    if (rc != -EACCES) {
        return rc == 1 ? 1 : 2;
    }

    if (fake.ncommands != 6) {
        return 3;
    }

    return fake.commands[5] == afpDelete ? 0 : 4;
}

/*!
 * @brief A link the server makes whole stays
 *
 * Five requests go out, and none is a delete.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_whole_link_stays(void)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    rc = make_link(&fake);

    if (rc != 0) {
        return rc == 1 ? 1 : 2;
    }

    return fake.ncommands == 5 ? 0 : 3;
}

/*!
 * @brief A data fork's open on an Apple server that copies takes the node ID
 *
 * A server copy checks the name against that node ID.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_apple_copy_open_takes_the_node_id(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int cnid = 0;
    int rc;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 77;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_TIMECAPSULE;
    fake.server->flags = kSupportsCopyfile;
    rc = ml_open(&fake.volume, "/file", O_RDONLY, &fp);

    if (rc == 0) {
        cnid = fp->cnid;
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);

    if (rc != 0) {
        return 2;
    }

    return cnid == 77 ? 0 : 3;
}

/* A second in 2026, the file's date in the settle cases */
#define DATE 1790000000LL
/* 1,000 s on the test's clock, a whole sixteenth, where most cases start */
#define WHOLE (16000 * AFP_SIXTEENTH_NS)

static uint64_t clock_ns;
static unsigned int clock_reads;

/*!
 * @brief Read the test's monotonic clock
 *
 * @returns its nanoseconds
 */
static uint64_t test_clock(void)
{
    __atomic_add_fetch(&clock_reads, 1, __ATOMIC_RELAXED);
    return __atomic_load_n(&clock_ns, __ATOMIC_RELAXED);
}

/*!
 * @brief Start the fake server as Netatalk on the test's clock, on a volume
 *        that keeps pages, and take its time from FPGetSrvrParms
 *
 * @param[in,out] fake    the fake server, zeroed
 * @param[in]     server  the server's time, a Unix second, or 0 for none
 * @param[in]     date    its file's modification date, a Unix second
 * @param[in]     start   the test's clock at the sample's arrival, in ns
 * @returns 0, or -1
 */
static int start_timed(struct afp_fake_server *fake, int64_t server,
                       int64_t date, uint64_t start)
{
    fake->server_time = server != 0 ? afp_date_from_unix(NULL, server) : 0;
    fake->params_date = afp_date_from_unix(NULL, date);

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    fake->server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake->server->monotonic = test_clock;
    fake->volume.extra_flags |= VOLUME_EXTRA_FLAGS_KEEPCACHE;
    __atomic_store_n(&clock_ns, start, __ATOMIC_RELAXED);

    if (afp_getsrvrparms(fake->server) != 0) {
        afp_fake_server_stop(fake);
        return -1;
    }

    return 0;
}

/*!
 * @brief Move the test's clock on, open the fake server's file for reading,
 *        and tell whether the open's stamp settled
 *
 * @param[in,out] fake  the started fake server
 * @param[in]     age   the nanoseconds the clock moves first
 * @returns 1 for a settled stamp, 0 for one not settled, or -1 for no stamp
 */
static int settles_after(struct afp_fake_server *fake, uint64_t age)
{
    struct afp_file_info *fp = NULL;
    int settled;
    __atomic_add_fetch(&clock_ns, age, __ATOMIC_RELAXED);

    if (ml_open(&fake->volume, "/file", O_RDONLY, &fp) != 0) {
        return -1;
    }

    settled = fp->stamped ? fp->open_settled : -1;
    ml_close(&fake->volume, fp);
    fork_record_put(fp);
    return settled;
}

/*!
 * @brief An open whose server time is past its date's second settles
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_open_past_its_dates_second_settles(void)
{
    struct afp_fake_server fake;
    int ret;
    memset(&fake, 0, sizeof(fake));

    if (start_timed(&fake, DATE + 1, DATE, WHOLE) != 0) {
        return 1;
    }

    ret = settles_after(&fake, 0) == 1 ? 0 : 2;
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief An open in its date's own second settles once 1 s and a sixteenth
 *        have passed since the server's time
 *
 * The sample counts whole seconds, and the margin takes a sixteenth in the
 * first 1,000 s.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_open_in_its_dates_second_settles_later(void)
{
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start_timed(&fake, DATE, DATE, WHOLE) != 0) {
        return 1;
    }

    if (settles_after(&fake, 0) != 0) {
        ret = 2;
    } else if (settles_after(&fake, AFP_SIXTEENTHS * AFP_SIXTEENTH_NS) != 0) {
        ret = 3;
    } else if (settles_after(&fake, AFP_SIXTEENTH_NS) != 1) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The sample's arrival rounds up to a sixteenth, so an age never
 *        reads more than has passed
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_samples_arrival_rounds_up(void)
{
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start_timed(&fake, DATE, DATE, WHOLE + AFP_SIXTEENTH_NS / 4) != 0) {
        return 1;
    }

    /* At once, then 16.75 sixteenths on, an age of 16 that less the margin's
     * sixteenth stays short of the date's second's end */
    if (settles_after(&fake, 0) != 0) {
        ret = 2;
    } else if (settles_after(&fake, 67 * AFP_SIXTEENTH_NS / 4) != 0) {
        ret = 3;
    } else if (settles_after(&fake, AFP_SIXTEENTH_NS) != 1) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The server's time allows 1 s of drift per 1,000 s since its sample,
 *        500 ppm for each clock
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_server_time_allows_for_drift(void)
{
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start_timed(&fake, DATE - 999, DATE, WHOLE) != 0) {
        return 1;
    }

    /* The margin, a sixteenth per 1,000 or part, is 17 from 16,001 on: the
     * time passes the date's second at 16,017, not at 16,010 or 16,016. */
    if (settles_after(&fake, 16010 * AFP_SIXTEENTH_NS) != 0) {
        ret = 2;
    } else if (settles_after(&fake, 6 * AFP_SIXTEENTH_NS) != 0) {
        ret = 3;
    } else if (settles_after(&fake, AFP_SIXTEENTH_NS) != 1) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A server reply with no time leaves no sample, and no open settles
 *
 * The file is dated before 2000, AFP's date 0.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_server_without_a_time_settles_nothing(void)
{
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start_timed(&fake, 0, AD_DATE_DELTA - 100, WHOLE) != 0) {
        return 1;
    }

    if (__atomic_load_n(&fake.server->time_sample, __ATOMIC_ACQUIRE) != 0) {
        ret = 2;
    } else if (settles_after(&fake, 16000 * AFP_SIXTEENTH_NS) != 0) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The keepcache=0 setting at readahead 0 asks no date
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_keepcache_off_without_readahead_asks_no_date(void)
{
    struct afp_fake_server fake;
    int ret;
    memset(&fake, 0, sizeof(fake));

    if (start_timed(&fake, DATE + 1, DATE, WHOLE) != 0) {
        return 1;
    }

    fake.volume.extra_flags &= ~VOLUME_EXTRA_FLAGS_KEEPCACHE;
    ret = settles_after(&fake, 0) == -1 ? 0 : 2;
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The keepcache=0 setting with read-ahead on asks the date, settles
 *        nothing and reads no clock
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_keepcache_off_with_readahead_reads_no_clock(void)
{
    struct afp_fake_server fake;
    int ret;
    memset(&fake, 0, sizeof(fake));

    if (start_timed(&fake, DATE + 1, DATE, WHOLE) != 0) {
        return 1;
    }

    fake.volume.extra_flags &= ~VOLUME_EXTRA_FLAGS_KEEPCACHE;
    fake.volume.readahead = 1;
    __atomic_store_n(&clock_reads, 0, __ATOMIC_RELAXED);
    ret = settles_after(&fake, 0) == 0 ? 0 : 2;

    if (ret == 0 && __atomic_load_n(&clock_reads, __ATOMIC_RELAXED) != 0) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*! @brief An open on a thread of its own, its reply held at the fake server */
struct held_open {
    struct afp_volume *volume;
    struct afp_file_info *fp;
    int result;
    pthread_t thread;
};

/*!
 * @brief Open the fake server's file for reading, for a case's thread
 *
 * @param[in,out] arg  the struct held_open
 * @returns NULL
 */
static void *open_apart(void *arg)
{
    struct held_open *o = arg;
    o->result = ml_open(o->volume, "/file", O_RDONLY, &o->fp);
    return NULL;
}

/*!
 * @brief Clear the server's time, as a resume does at its start
 *
 * @param[in,out] fake  the fake server
 */
static void resume_clears(struct afp_fake_server *fake)
{
    __atomic_store_n(&fake->server->time_sample, 0, __ATOMIC_RELEASE);
}

/*!
 * @brief Move the test's clock 5 s on
 *
 * @param[in,out] fake  unused
 */
static void clock_moves_on(struct afp_fake_server *fake)
{
    (void) fake;
    __atomic_add_fetch(&clock_ns, 80 * AFP_SIXTEENTH_NS, __ATOMIC_RELAXED);
}

/*!
 * @brief Open the file with its reply held, act while the reply is out, and
 *        tell whether the open's stamp settled
 *
 * @param[in,out] fake  the started fake server, holding afpOpenFork
 * @param[in]     act   what happens between the ask and the reply
 * @returns 1 for a settled stamp, 0 for one not settled, or -1 where the hold
 *          or the open failed or no stamp came
 */
static int settles_across(struct afp_fake_server *fake,
                          void (*act)(struct afp_fake_server *))
{
    struct held_open o = { .volume = &fake->volume, .result = -1 };
    int held;
    int settled = -1;

    if (pthread_create(&o.thread, NULL, open_apart, &o) != 0) {
        return -1;
    }

    held = afp_fake_server_wait_held(fake) == 0;

    if (held) {
        act(fake);
    }

    afp_fake_server_release(fake);
    pthread_join(o.thread, NULL);

    if (o.result == 0) {
        settled = held && o.fp->stamped ? o.fp->open_settled : -1;
        ml_close(&fake->volume, o.fp);
        fork_record_put(o.fp);
    }

    return settled;
}

/*!
 * @brief A resume between an open's ask and its reply settles nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_resume_during_an_open_settles_nothing(void)
{
    struct afp_fake_server fake;
    int ret;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpOpenFork;

    if (start_timed(&fake, DATE + 2, DATE, WHOLE) != 0) {
        return 1;
    }

    ret = settles_across(&fake, resume_clears) == 0 ? 0 : 2;
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A server time that passes the date's second while the open's reply
 *        is out settles nothing; the next open settles
 *
 * A write may start after the ask and keep the date.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_open_settles_by_the_time_at_its_ask(void)
{
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpOpenFork;

    if (start_timed(&fake, DATE, DATE, WHOLE) != 0) {
        return 1;
    }

    if (settles_across(&fake, clock_moves_on) != 0) {
        ret = 2;
    } else if (settles_after(&fake, 0) != 1) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Run the open-fork record and link checks as TAP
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
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_refused_truncation_at_open_unlists_its_record(), 0,
             "a truncation refused at open leaves no record listed");
    TEST_int(utest_readlink_record_names_the_link(), 0,
             "a link's read lists a record naming the link and its fork");
    TEST_int(utest_symlink_record_names_the_link(), 0,
             "a link's creation lists a record naming the link and its fork");
    TEST_int(utest_truncate_record_is_the_opens(), 0,
             "a resource fork's truncation lists the open's record");
    TEST_int(utest_target_filling_the_buffer_is_cut(), 0,
             "a link target filling the buffer is cut to fit it");
    TEST_int(utest_target_that_fits_precomposed_is_whole(), 0,
             "a link target whose precomposed form fits comes back whole");
    TEST_int(utest_cut_target_keeps_whole_characters(), 0,
             "a cut UTF-8 link target keeps whole characters");
    TEST_int(utest_target_keeps_its_separators(), 0,
             "a link target keeps its separators");
    TEST_int(utest_malformed_target_keeps_its_colons(), 0,
             "a malformed link target keeps the colons it converts to");
    TEST_int(utest_link_reads_on_a_read_only_volume(), 0,
             "a link reads on a volume that refuses an open for writing");
    TEST_int(utest_link_over_a_file_leaves_it(), 0,
             "a link over a file fails and leaves the file");
    TEST_int(utest_refused_write_deletes_the_link(), 0,
             "a link whose write is refused is deleted");
    TEST_int(utest_refused_finder_info_deletes_the_link(), 0,
             "a link whose Finder information is refused is deleted");
    TEST_int(utest_whole_link_stays(), 0,
             "a link the server makes whole stays");
    TEST_int(utest_apple_copy_open_takes_the_node_id(), 0,
             "an open on an Apple server that copies takes the node ID");
    TEST_int(utest_an_open_past_its_dates_second_settles(), 0,
             "an open whose server time is past its date's second settles");
    TEST_int(utest_an_open_in_its_dates_second_settles_later(), 0,
             "an open in its date's second settles 1 s and a sixteenth on");
    TEST_int(utest_the_samples_arrival_rounds_up(), 0,
             "the sample's arrival rounds up, so an age never reads high");
    TEST_int(utest_the_server_time_allows_for_drift(), 0,
             "the server's time allows 1 s of drift per 1,000 s");
    TEST_int(utest_a_server_without_a_time_settles_nothing(), 0,
             "a server reply with no time settles no open");
    TEST_int(utest_keepcache_off_without_readahead_asks_no_date(), 0,
             "keepcache=0 at readahead 0 asks no date");
    TEST_int(utest_keepcache_off_with_readahead_reads_no_clock(), 0,
             "keepcache=0 with read-ahead on settles no open and reads no "
             "clock");
    TEST_int(utest_a_resume_during_an_open_settles_nothing(), 0,
             "a resume between an open's ask and its reply settles nothing");
    TEST_int(utest_an_open_settles_by_the_time_at_its_ask(), 0,
             "an open settles by the server's time at its ask");
    return test_tap_finish();
}
