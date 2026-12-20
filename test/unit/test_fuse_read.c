/*
 * test_fuse_read.c: the FUSE read member's reads into its worker's buffer
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of the FUSE read member's buffer, which grows to any
 *        request in whole pages, and of the mount's arguments
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "afp_fake_server.h"
#include "fuse/fuse_error.h"
#include "fuse/fuse_fs.h"
#include "lib/client.h"
#include "lib/forklist.h"
#include "lib/midlevel.h"
#include "lib/testpoint.h"
#include "tap.h"

/* A read of 4 MiB, past every mount's max_write */
#define READ_SIZE (4U * 1024U * 1024U)
#define FILE_SIZE (READ_SIZE + 1000U)
#define PAGE 4096U

static int grow_fails;

/*!
 * @brief Fail the read buffer's growth where the case asks
 *
 * @param[in] point   the point reached
 * @param[in] object  unused
 * @returns 1 at the growth while grow_fails is set, else 0
 */
static int fail_growth(enum afpc_point point, void *object)
{
    (void) object;
    return point == AFPC_POINT_READ_GROW && grow_fails;
}

static char last_error[512];
static char last_warning[512];
static char last_info[512];

/*!
 * @brief Keep the library's last error, warning and INFO line and swallow
 *        its other lines, which would land in the TAP stream
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  the line's level
 * @param[in] message   the line
 */
static void quiet_log(void *priv, enum logtypes logtype, int loglevel,
                      const char *message)
{
    (void) priv;
    (void) logtype;

    if (loglevel == LOG_ERR) {
        snprintf(last_error, sizeof(last_error), "%s", message);
    } else if (loglevel == LOG_WARNING) {
        snprintf(last_warning, sizeof(last_warning), "%s", message);
    } else if (loglevel == LOG_INFO) {
        snprintf(last_info, sizeof(last_info), "%s", message);
    }
}

static struct libafpclient quiet_client = {
    .log_for_client = quiet_log,
};

/*!
 * @brief Whether bytes read are the fake file's at their offset
 *
 * @param[in] bytes   the bytes
 * @param[in] n       how many
 * @param[in] offset  the file offset of the first
 * @returns 1 where every byte matches
 */
static int bytes_match(const char *bytes, size_t n, uint64_t offset)
{
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char) bytes[i] != afp_fake_server_byte(offset + i)) {
            return 0;
        }
    }

    return 1;
}

/*! @brief What a read's answer received */
struct read_seen {
    uint64_t at;            /*!< the read's first byte */
    const char *first;      /*!< its first piece's bytes, or NULL */
    unsigned int calls;
    size_t got;
    int error;
    int matches;            /*!< whether every byte is the file's */
};

/*!
 * @brief A read's answer that notes its bytes, as the read member's reply
 *        would send them
 *
 * @param[in,out] arg     the struct read_seen
 * @param[in]     pieces  the read's bytes
 * @param[in]     count   how many pieces
 * @param[in]     eof     unused
 * @param[in]     error   0, or the read's negative errno
 * @returns error
 */
static int see_read(void *arg, const struct iovec *pieces,
                    unsigned int count, int eof, int error)
{
    struct read_seen *s = arg;
    uint64_t at = s->at;
    (void) eof;
    s->calls++;
    s->first = count ? pieces[0].iov_base : NULL;
    s->got = 0;
    s->error = error;
    s->matches = 1;

    for (unsigned int i = 0; i < count; i++) {
        s->matches &= bytes_match(pieces[i].iov_base, pieces[i].iov_len, at);
        at += pieces[i].iov_len;
        s->got += pieces[i].iov_len;
    }

    return error;
}

/*!
 * @brief Read through the read member into a fresh struct read_seen
 *
 * @param[in]     volume  the fork's volume
 * @param[in,out] fp      the fork
 * @param[in]     size    the bytes asked
 * @param[in]     offset  where they start
 * @param[out]    s       receives what the answer saw
 * @returns the read member's answer
 */
static int read_through(struct afp_volume *volume, struct afp_file_info *fp,
                        size_t size, uint64_t offset, struct read_seen *s)
{
    memset(s, 0, sizeof(*s));
    s->at = offset;
    return afp_fuse_read(volume, fp, size, (off_t) offset, see_read, s);
}

/*!
 * @brief The read member's buffer grows to each request on a page, its
 *        answer called once, with ENOMEM where the buffer cannot grow
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_grows_to_the_request(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct read_seen s;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.read_file = 1;
    fake.read_pattern = 1;
    fake.data_length = FILE_SIZE;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    /* A read of the request takes four of the server's quanta. */
    fake.server->quantum = 1024U * 1024U;

    if (ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (read_through(&fake.volume, fp, READ_SIZE, 0, &s) != 0
            || s.calls != 1 || s.got != READ_SIZE) {
        printf("# a read of %u bytes answered %zu\n", READ_SIZE, s.got);
        ret = 3;
    } else if ((uintptr_t) s.first % PAGE != 0) {
        ret = 4;
    } else if (!s.matches) {
        ret = 5;
    }

    if (ret == 0) {
        ret = read_through(&fake.volume, fp, READ_SIZE, READ_SIZE, &s) == 0
              && s.calls == 1 && s.got == FILE_SIZE - READ_SIZE && s.matches
              ? 0 : 6;
    }

    if (ret == 0) {
        grow_fails = 1;
        ret = read_through(&fake.volume, fp, 2U * READ_SIZE, 0, &s) == -ENOMEM
              && s.calls == 1 && s.got == 0 ? 0 : 7;
        grow_fails = 0;
    }

    if (ret == 0) {
        ret = read_through(&fake.volume, fp, READ_SIZE, 0, &s) == 0
              && s.calls == 1 && s.got == READ_SIZE && s.matches ? 0 : 8;
    }

    if (ret == 0) {
        last_warning[0] = '\0';
        ret = read_through(&fake.volume, fp, READ_SIZE, FILE_SIZE, &s) == 0
              && s.calls == 1 && s.got == 0 && last_warning[0] == '\0'
              ? 0 : 9;
    }

    ml_close(&fake.volume, fp);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A mount with max_threads= fails at its arguments, the error naming it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_max_threads_fails_the_mount(void)
{
    char a0[] = "afpfs";
    char a1[] = "-f";
    char a2[] = "-o";
    char a3[] = "max_threads=4";
    char a4[] = "/nonexistent";
    char *argv[] = { a0, a1, a2, a3, a4, NULL };
    struct afp_volume volume;
    int ret;
    memset(&volume, 0, sizeof(volume));
    last_error[0] = '\0';
    ret = afp_fuse_main(5, argv, &volume);
    report_fuse_errors(NULL, 0);

    if (ret != 1) {
        printf("# afp_fuse_main answered %d\n", ret);
        return 1;
    }

    return strstr(last_error, "max_threads=4") ? 0 : 2;
}

/*!
 * @brief macOS's iosize= is the request unit with a window, and a user's
 *        larger one is taken down to it on any mount
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_iosize_follows_the_request_unit(void)
{
    static const struct {
        unsigned int quantum;
        unsigned int readahead;
        unsigned int asked;
        unsigned int want;
        int logged;
    } cases[] = {
        { 4194304, 16, 0, 1048576, 0 },
        { 1077248, 16, 0, 1048576, 0 },
        { 1048576, 16, 0, 1048576, 0 },
        { 528384, 16, 0, 524288, 0 },
        { 4194304, 16, 4194304, 1048576, 1 },
        { 1048576, 16, 4194304, 1048576, 1 },
        { 528384, 16, 4194304, 524288, 1 },
        { 1048576, 16, 1048576, 1048576, 0 },
        { 1077248, 16, 262144, 262144, 0 },
        /* With no window a larger iosize= is taken down too, none added */
        { 1077248, 0, 4194304, 1048576, 1 },
        { 1077248, 0, 65536, 65536, 0 },
        { 1077248, 0, 0, 0, 0 },
    };
    struct afp_server server;
    struct afp_volume volume;
    memset(&server, 0, sizeof(server));
    memset(&volume, 0, sizeof(volume));
    volume.server = &server;
    snprintf(volume.volume_name_printable,
             sizeof(volume.volume_name_printable), "share");

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        unsigned int got;
        server.quantum = cases[i].quantum;
        volume.readahead = cases[i].readahead;
        last_info[0] = '\0';
        got = afp_fuse_iosize(&volume, cases[i].asked);

        if (got != cases[i].want) {
            printf("# case %zu gave %u\n", i, got);
            return (int) i + 1;
        }

        if ((last_info[0] != '\0') != cases[i].logged) {
            printf("# case %zu logged \"%s\"\n", i, last_info);
            return (int) i + 21;
        }
    }

    volume.readahead = 0;
    return 0;
}

/*!
 * @brief Run the read member's cases as TAP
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
    afpc_set_test_point(fail_growth);
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_read_grows_to_the_request(), 0,
             "a read past max_write reads every byte into a buffer on a "
             "page, a growth without memory answers ENOMEM, and a read "
             "from the end answers nothing with no warning");
    TEST_int(utest_max_threads_fails_the_mount(), 0,
             "a mount with max_threads= fails at its arguments, the error "
             "naming the option");
    TEST_int(utest_iosize_follows_the_request_unit(), 0,
             "macOS's iosize= is the request unit on a mount with a "
             "window, a user's larger one taken down to it with a line at "
             "INFO on any mount, a smaller one kept, and no window adds "
             "none");
    return test_tap_finish();
}
