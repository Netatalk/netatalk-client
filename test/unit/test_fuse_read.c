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

/* macFUSE's read with -o iosize=4194304, past every mount's max_write */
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

/*!
 * @brief Keep the library's last error and warning and swallow its other
 *        lines, which would land in the TAP stream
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

/*!
 * @brief A read past max_write fills a buffer on a page; a failed growth
 *        answers ENOMEM; a read from the end answers nothing, with no warning
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_grows_to_the_request(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    char *bytes = NULL;
    ssize_t got;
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

    got = afp_fuse_read(&fake.volume, fp, READ_SIZE, 0, &bytes);

    if (got != (ssize_t) READ_SIZE) {
        printf("# a read of %u bytes answered %zd\n", READ_SIZE, got);
        ret = 3;
    } else if ((uintptr_t) bytes % PAGE != 0) {
        ret = 4;
    } else if (!bytes_match(bytes, READ_SIZE, 0)) {
        ret = 5;
    }

    if (ret == 0) {
        got = afp_fuse_read(&fake.volume, fp, READ_SIZE, READ_SIZE, &bytes);
        ret = got == (ssize_t)(FILE_SIZE - READ_SIZE)
              && bytes_match(bytes, (size_t) got, READ_SIZE) ? 0 : 6;
    }

    if (ret == 0) {
        grow_fails = 1;
        got = afp_fuse_read(&fake.volume, fp, 2U * READ_SIZE, 0, &bytes);
        grow_fails = 0;
        ret = got == -ENOMEM ? 0 : 7;
    }

    if (ret == 0) {
        got = afp_fuse_read(&fake.volume, fp, READ_SIZE, 0, &bytes);
        ret = got == (ssize_t) READ_SIZE && bytes_match(bytes, READ_SIZE, 0)
              ? 0 : 8;
    }

    if (ret == 0) {
        last_warning[0] = '\0';
        got = afp_fuse_read(&fake.volume, fp, READ_SIZE, FILE_SIZE, &bytes);
        ret = got == 0 && last_warning[0] == '\0' ? 0 : 9;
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
    return test_tap_finish();
}
