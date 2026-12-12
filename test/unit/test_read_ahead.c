/*
 * test_read_ahead.c: the reads of an open fork on a volume with a window
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of an open fork's reads on a volume with a window,
 *        against the fake AFP server
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/dsi.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "tap.h"

/* The quantum of the cases' sessions */
#define QUANTUM 65536

/* A file of sixteen quanta, each byte of which tells its place */
static unsigned char file[16 * QUANTUM];

/* What another client did to the file a window is open on, */
#define CHANGED 1
#define RESIZED 2
/* and how its reader comes to see it, where not by a stat of its name. */
#define AWAY 1
#define LISTED 2
#define SPELLED 3

/*!
 * @brief Drop a log line of the library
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
 * @brief Start a fake server with the file, whose volume has a window
 *
 * @param[in,out] fake    the fake server, zeroed and with its knobs set
 * @param[in]     window  the requests its reads and writes keep on their way
 * @returns 0, or -1
 */
static int start(struct afp_fake_server *fake, unsigned int window)
{
    for (size_t i = 0; i < sizeof(file); i++) {
        file[i] = (unsigned char)(i * 7 + i / 256 + i / QUANTUM);
    }

    fake->file_params = 1;
    fake->params_cnid = 7;
    fake->file_data = file;

    if (fake->file_data_len == 0) {
        fake->file_data_len = sizeof(file);
    }

    /* The length a stat shows is the length the reads find. */
    fake->data_length = (uint32_t) fake->file_data_len;

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    fake->server->quantum = QUANTUM;
    fake->volume.mapping = AFP_MAPPING_COMMON;
    fake->volume.readahead = window;
    fake->volume.writebehind = window;
    fake->volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    return 0;
}

/*!
 * @brief Count the FPReadExt requests the server received for an offset
 *
 * @param[in,out] fake    the fake server
 * @param[in]     offset  where the requests counted start
 * @param[out]    upto    receives the furthest end of any FPReadExt, or NULL
 * @param[out]    most    receives the most bytes one asked for, or NULL
 * @returns the count
 */
static unsigned int asked_at(struct afp_fake_server *fake, uint64_t offset,
                             uint64_t *upto, uint64_t *most)
{
    unsigned int found = 0;
    uint64_t furthest = 0;
    uint64_t largest = 0;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        uint64_t start;
        uint64_t count;

        if (fake->commands[i] != afpReadExt) {
            continue;
        }

        start = afp_fake_server_value_of(fake, (int) i, 4);
        count = afp_fake_server_value_of(fake, (int) i, 12);
        found += start == offset;
        furthest = start + count > furthest ? start + count : furthest;
        largest = count > largest ? count : largest;
    }

    pthread_mutex_unlock(&fake->lock);

    if (upto) {
        *upto = furthest;
    }

    if (most) {
        *most = largest;
    }

    return found;
}

/*!
 * @brief Wait until the server has received a count of FPReadExt at an offset
 *
 * @param[in,out] fake    the fake server
 * @param[in]     offset  where the requests start
 * @param[in]     want    the count
 * @returns 1 once the count is want, 0 when it is not after two seconds
 */
static int asked_times(struct afp_fake_server *fake, uint64_t offset,
                       unsigned int want)
{
    const struct timespec step = { 0, 5 * 1000 * 1000 };

    for (int waited = 0; waited <= 2000; waited += 5) {
        if (asked_at(fake, offset, NULL, NULL) == want) {
            return 1;
        }

        nanosleep(&step, NULL);
    }

    return 0;
}

/*!
 * @brief Wait until the server has received one FPReadExt at an offset
 *
 * @param[in,out] fake    the fake server
 * @param[in]     offset  where the request starts
 * @returns 1 once the count is 1, 0 when it is not after two seconds
 */
static int asked_before(struct afp_fake_server *fake, uint64_t offset)
{
    return asked_times(fake, offset, 1);
}

/*!
 * @brief Wait until one request of a command is all the session's queue holds
 *
 * @param[in,out] fake     the fake server
 * @param[in]     command  the AFP command
 * @returns 1 once the queue holds it alone, 0 when not after two seconds
 */
static int alone_queued(struct afp_fake_server *fake, uint8_t command)
{
    const struct timespec step = { 0, 5 * 1000 * 1000 };

    for (int waited = 0; waited <= 2000; waited += 5) {
        const struct dsi_request *p;
        int alone;
        pthread_mutex_lock(&fake->server->request_queue_mutex);
        p = fake->server->command_requests;
        alone = p != NULL && p->next == NULL && p->subcommand == command;
        pthread_mutex_unlock(&fake->server->request_queue_mutex);

        if (alone) {
            return 1;
        }

        nanosleep(&step, NULL);
    }

    return 0;
}

/*!
 * @brief Wait until every request on the session's queue is answered
 *
 * @param[in,out] fake  the fake server
 * @returns 1 once none waits for its reply, 0 when one does after two seconds
 */
static int all_answered(struct afp_fake_server *fake)
{
    const struct timespec step = { 0, 5 * 1000 * 1000 };

    for (int waited = 0; waited <= 2000; waited += 5) {
        int waiting = 0;
        pthread_mutex_lock(&fake->server->request_queue_mutex);

        for (const struct dsi_request *p = fake->server->command_requests; p;
                p = p->next) {
            waiting |= !p->done_waiting;
        }

        pthread_mutex_unlock(&fake->server->request_queue_mutex);

        if (!waiting) {
            return 1;
        }

        nanosleep(&step, NULL);
    }

    return 0;
}

/*!
 * @brief Read a piece of the file through a fork and compare it
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] fp      the open fork
 * @param[in]     offset  where the piece starts
 * @param[in]     size    its length, a quantum at most
 * @returns 1 when the read returns size bytes that are the file's, else 0
 */
static int reads_its_bytes(struct afp_fake_server *fake,
                           struct afp_file_info *fp, size_t offset,
                           size_t size)
{
    static char buf[QUANTUM];
    int eof = 0;
    memset(buf, 0xee, sizeof(buf));
    return ml_read(&fake->volume, buf, size, (off_t) offset, fp, &eof)
           == (int) size && memcmp(buf, file + offset, size) == 0;
}

/*!
 * @brief Read quanta of the file in a row through a fork and compare them
 *
 * @param[in,out] fake  the fake server
 * @param[in,out] fp    the open fork
 * @param[in]     from  the first quantum
 * @param[in]     upto  the quantum after the last
 * @returns 1 when every read returns its quantum of the file's bytes, else 0
 */
static int reads_quanta(struct afp_fake_server *fake,
                        struct afp_file_info *fp, size_t from, size_t upto)
{
    for (size_t i = from; i < upto; i++) {
        if (!reads_its_bytes(fake, fp, i * QUANTUM, QUANTUM)) {
            return 0;
        }
    }

    return 1;
}

/*!
 * @brief A fork read in order has its next bytes asked for before it reads them
 *
 * A window opens once 64 KiB are read in a row, here at the third read.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reads_in_order_read_ahead(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    /* From the fourth read on, the quantum that holds it was asked for. */
    for (size_t i = 0; ret == 0 && i < 16; i++) {
        if (i >= 3 && !asked_before(&fake, i / 2 * QUANTUM)) {
            ret = 10 + (int) i;
        } else if (!reads_its_bytes(&fake, fp, i * (QUANTUM / 2),
                                    QUANTUM / 2)) {
            ret = 30 + (int) i;
        } else if (i < 2
                   && !afp_fake_server_count_becomes(&fake, afpReadExt,
                                                     (unsigned int) i + 1)) {
            ret = 3;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    for (size_t i = 0; ret == 0 && i < 8; i++) {
        if (asked_at(&fake, i * QUANTUM, NULL, NULL) != 1) {
            ret = 50 + (int) i;
        }
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window's requests are quanta, from the read that opens it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_windows_requests_are_quanta(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t upto = 0;
    uint64_t most = 0;
    int opened;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->quantum = 524288;

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (size_t i = 0; ret == 0 && i < 12; i++) {
        if (!reads_its_bytes(&fake, fp, i * (QUANTUM / 2), QUANTUM / 2)) {
            ret = 3;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    /* The third read opened the window: its request's count is a quantum. */
    opened = afp_fake_server_request_of(&fake, afpReadExt, 2);

    if (ret == 0 && afp_fake_server_value_of(&fake, opened, 12) != 524288) {
        ret = 5;
    }

    /* The two reads before it, the quantum, and the rest with a byte. */
    if (ret == 0 && (afp_fake_server_count(&fake, afpReadExt) != 4
                     || asked_at(&fake, QUANTUM, &upto, &most) != 1
                     || most != 524288 || upto != sizeof(file) + 1)) {
        ret = 6;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Each reply a reader reads lets its window ask two more quanta
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_each_reply_read_asks_two_more_quanta(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto = 0;
    uint64_t most = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 16) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (size_t i = 0; ret == 0 && i < 6; i++) {
        unsigned int asked = 2 * (unsigned int) i + 4;

        if (!reads_its_bytes(&fake, fp, i * QUANTUM, QUANTUM)) {
            ret = 3;
        } else if (!afp_fake_server_count_becomes(&fake, afpReadExt, asked)
                   || asked_at(&fake, 0, &upto, &most) != 1
                   || most != QUANTUM || upto != asked * QUANTUM) {
            ret = 10 + (int) i;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    /* Nothing more went out behind the last read. */
    if (ret == 0 && afp_fake_server_count(&fake, afpReadExt) != 14) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window asks for more as its replies are read, not its reads
 *
 * Each reply holds two reads: the second earns the window no more quanta.
 *
 * @param[in] reads  how many reads of 64 KiB in a row, 3 or 4
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_grows_by_the_replies_read(unsigned int reads)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 16) != 0) {
        return 1;
    }

    fake.server->quantum = 2 * QUANTUM;

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (unsigned int i = 0; ret == 0 && i < reads; i++) {
        if (!reads_its_bytes(&fake, fp, i * QUANTUM, QUANTUM)) {
            ret = 3;
        }
    }

    /* The close's reply follows every request the reads sent. */
    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpReadExt)
            != (reads < 4 ? 6U : 8U)) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read of 64 KiB opens a window at once, wherever it starts
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_large_read_opens_a_window(void)
{
    static char buf[QUANTUM];
    const size_t at = 4 * QUANTUM;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t most = 0;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->quantum = 524288;

    /* The stat shows the length, where the window ends. */
    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_read(&fake.volume, buf, sizeof(buf), (off_t) at, fp, &eof)
               != (int) sizeof(buf)
               || memcmp(buf, file + at, sizeof(buf)) != 0) {
        ret = 3;
    } else if (!afp_fake_server_count_becomes(&fake, afpReadExt, 2)
               || asked_at(&fake, at, NULL, &most) != 1 || most != 524288) {
        /* Two requests reach the end, the first a quantum holding the read. */
        ret = 5;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A lone read under 64 KiB goes as it is; one of 64 KiB opens a window
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_of_64_kib_opens_a_window(void)
{
    const size_t under = 65535;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t most = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (!reads_its_bytes(&fake, fp, 4 * QUANTUM, under)
               || asked_at(&fake, 4 * QUANTUM, NULL, &most) != 1
               || most != under) {
        /* Its one request is the read's own, not a window's quantum. */
        ret = 3;
    } else if (!reads_its_bytes(&fake, fp, 8 * QUANTUM, QUANTUM)
               || !afp_fake_server_count_becomes(&fake, afpReadExt, 5)
               || asked_at(&fake, 8 * QUANTUM, NULL, NULL) != 1
               || asked_at(&fake, 11 * QUANTUM, NULL, NULL) != 1) {
        /* This one's window asks for the next three quanta too. */
        ret = 4;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read that reaches the length the mount showed opens no window
 *
 * Its request is the caller's quantum, not a window's length and a byte.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_of_a_whole_file_opens_no_window(void)
{
    static char buf[QUANTUM];
    const size_t length = 40000;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t most = 0;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_data_len = length;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_read(&fake.volume, buf, sizeof(buf), 0, fp, &eof)
               != (int) length || memcmp(buf, file, length) != 0) {
        ret = 3;
    } else if (afp_fake_server_count(&fake, afpReadExt) != 1
               || asked_at(&fake, 0, NULL, &most) != 1 || most != QUANTUM) {
        ret = 5;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window's last request reaches one byte past the length shown
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_ends_at_the_length_shown(void)
{
    const size_t length = 3 * QUANTUM + 1000;
    static char buf[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t upto = 0;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_data_len = length;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 3)) {
        ret = 3;
    }

    if (ret == 0 && (!asked_before(&fake, 3 * QUANTUM)
                     || ml_read(&fake.volume, buf, sizeof(buf), 3 * QUANTUM,
                                fp, &eof) != 1000 || !eof
                     || memcmp(buf, file + 3 * QUANTUM, 1000) != 0)) {
        ret = 4;
    }

    if (ret == 0 && !afp_fake_server_queued_becomes(&fake, 0)) {
        ret = 5;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 6;
    }

    if (ret == 0 && (asked_at(&fake, 3 * QUANTUM, &upto, NULL) != 1
                     || upto != length + 1)) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Reads that reach a fork out of order are served by its window
 *
 * The kernel sends a file's reads to several threads, in no certain order.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reads_out_of_order_are_served(void)
{
    static const size_t order[] = { 0, 1, 2, 4, 3, 6, 5, 7 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (size_t i = 0; ret == 0 && i < sizeof(order) / sizeof(order[0]); i++) {
        if (!reads_its_bytes(&fake, fp, order[i] * QUANTUM, QUANTUM)) {
            ret = 10 + (int) i;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 3;
    }

    for (size_t i = 0; ret == 0 && i < 8; i++) {
        if (asked_at(&fake, i * QUANTUM, NULL, NULL) != 1) {
            ret = 20 + (int) i;
        }
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Whether the server was asked for a byte of the file twice
 *
 * @param[in,out] fake  the fake server
 * @returns 1 when two FPReadExt of its first 64 requests overlap, else 0
 */
static int asked_twice(struct afp_fake_server *fake)
{
    uint64_t starts[64];
    uint64_t ends[64];
    unsigned int n = 0;
    int twice = 0;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        uint64_t start;
        uint64_t count;

        if (fake->commands[i] != afpReadExt) {
            continue;
        }

        start = afp_fake_server_value_of(fake, (int) i, 4);
        count = afp_fake_server_value_of(fake, (int) i, 12);

        for (unsigned int k = 0; k < n; k++) {
            twice |= start < ends[k] && starts[k] < start + count;
        }

        starts[n] = start;
        ends[n++] = start + count;
    }

    pthread_mutex_unlock(&fake->lock);
    return twice;
}

/*!
 * @brief A window serves reads smaller than the ones it asked for
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_serves_smaller_reads(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t most = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (size_t i = 0; ret == 0 && i < 16; i++) {
        if (!reads_its_bytes(&fake, fp, i * (QUANTUM / 2), QUANTUM / 2)) {
            ret = 10 + (int) i;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 3;
    }

    (void) asked_at(&fake, 0, NULL, &most);

    if (ret == 0 && asked_twice(&fake)) {
        ret = 4;
    } else if (ret == 0 && most != QUANTUM) {
        /* The reads are half quanta: a request of a quantum is the window's. */
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A range read twice leaves its request in the window
 *
 * The kernel asks again for pages it dropped, as at another open of the file.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_range_read_twice_keeps_its_request(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    /* Read twice: the second quarter of the window's quantum at 128 KiB. */
    for (size_t at = 0; ret == 0 && at < 8 * QUANTUM; at += QUANTUM / 4) {
        if (!reads_its_bytes(&fake, fp, at, QUANTUM / 4)
                || (at == 2 * QUANTUM + QUANTUM / 4
                    && !reads_its_bytes(&fake, fp, at, QUANTUM / 4))) {
            ret = 3;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    if (ret == 0 && asked_twice(&fake)) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window ends once the file is seen to have changed, and not before
 *
 * A read after more than a second away looks at the file first.
 *
 * @param[in] changed  CHANGED, RESIZED, or 0 for none
 * @param[in] look     0 for a stat of the name, or SPELLED, LISTED or AWAY
 * @returns 0, or the number of the step that failed
 */
static int utest_the_window_follows_the_file(int changed, int look)
{
    const struct timespec stays_away = { 1, 200 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_listing l;
    struct stat st;
    char path[112] = "/f";
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));

    if (look == LISTED) {
        fake.listing_entries = 1;
        fake.listing_page = 200;
        fake.listing_lengths = 1;
    }

    fake.cnid_by_name = look == SPELLED;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The folder the server lists, and its file as the listing names it. */
    if (look == LISTED) {
        afp_fake_server_list_dir(&fake, path, sizeof(path));
    }

    /* The kernel looks a file up before it opens it. */
    if (ml_getattr(&fake.volume, path, &st) != 0
            || ml_open(&fake.volume, path, O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 4)) {
        ret = 3;
    }

    /* The window holds the next two quanta before any change. */
    if (ret == 0 && (!asked_before(&fake, 4 * QUANTUM)
                     || !asked_before(&fake, 5 * QUANTUM)
                     || !all_answered(&fake))) {
        ret = 4;
    }

    if (ret == 0 && changed == CHANGED) {
        memset(file + 4 * QUANTUM, 0xab, sizeof(file) - 4 * QUANTUM);
        fake.params_date = htonl(600000000);
    } else if (ret == 0 && changed == RESIZED) {
        __atomic_store_n(&fake.data_length,
                         (uint32_t)(sizeof(file) - QUANTUM),
                         __ATOMIC_RELAXED);
    }

    if (look == AWAY) {
        nanosleep(&stays_away, NULL);
    } else if (look == LISTED) {
        if (ret == 0 && (ml_list_directory(&fake.volume, "/dir", &l) != 0
                         || l.count != 1)) {
            ret = 5;
        }

        afp_listing_free(&l);
    } else if (ret == 0 && ml_getattr_fresh(&fake.volume,
                                            look == SPELLED ? "/F" : path,
                                            &st) != 0) {
        ret = 5;
    }

    /* A change has the server asked for the next two quanta again. */
    if (ret == 0 && (!reads_its_bytes(&fake, fp, 4 * QUANTUM, QUANTUM)
                     || asked_at(&fake, 4 * QUANTUM, NULL, NULL)
                     != (changed ? 2U : 1U)
                     || !reads_its_bytes(&fake, fp, 5 * QUANTUM, QUANTUM)
                     || asked_at(&fake, 5 * QUANTUM, NULL, NULL)
                     != (changed ? 2U : 1U))) {
        ret = 6;
    }

    /* The lookup, then the stat, the listing's count or the reader's look. */
    if (ret == 0 && afp_fake_server_count(&fake, afpGetFileDirParms) != 2U) {
        ret = 8;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window's reads ask for the server's quantum
 *
 * The quantum is a mebibyte and seven pages, as Netatalk grows it for a link.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_windows_reads_ask_for_the_quantum(void)
{
    /* The file's first mebibyte is the other cases' file. */
    static unsigned char large[3 * 1048576];
    static char buf[2 * 1048576];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t most = 0;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    for (size_t i = 0; i < sizeof(large); i++) {
        large[i] = (unsigned char)(i * 7 + i / 256 + i / QUANTUM);
    }

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->quantum = 1077248;
    fake.file_data = large;
    fake.file_data_len = sizeof(large);
    fake.data_length = (uint32_t) sizeof(large);

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 2)) {
        ret = 3;
    }

    if (ret == 0 && (ml_read(&fake.volume, buf, sizeof(buf), 2 * QUANTUM, fp,
                             &eof) != (int) sizeof(buf)
                     || memcmp(buf, large + 2 * QUANTUM, sizeof(buf)) != 0)) {
        ret = 4;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 5;
    }

    asked_at(&fake, 0, NULL, &most);

    if (ret == 0 && most != 1077248) {
        ret = 6;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window's reads ask for no more than the quantum of the moment
 *
 * After the open, the session's connection has half the quantum.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_asks_for_the_quantum_of_the_moment(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t most = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    fake.server->quantum = QUANTUM / 2;

    /* The window the first read opens asks for all three reads. */
    for (size_t i = 0; ret == 0 && i < 3; i++) {
        if (!reads_its_bytes(&fake, fp, i * QUANTUM, QUANTUM)) {
            ret = 3;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    asked_at(&fake, 0, NULL, &most);

    if (ret == 0 && most != QUANTUM / 2) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window of one keeps one quantum on its way
 *
 * The fifth read of 16 KiB opens the window.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_of_one_keeps_one_quantum_on_its_way(void)
{
    const size_t reads = 16;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t most = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 1) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (size_t i = 0; ret == 0 && i < reads; i++) {
        if (!reads_its_bytes(&fake, fp, i * 16384, 16384)) {
            ret = 3;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    if (ret == 0 && (afp_fake_server_count(&fake, afpReadExt) != 7
                     || asked_at(&fake, 4 * 16384, NULL, &most) != 1
                     || most != QUANTUM)) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/* How utest_a_short_file_is_read_whole() reads its file, whole or not */
#define AT_START 0
#define OF_ONE 1
#define ELSEWHERE 2
#define RAISED 3
#define LONGER 4
#define EXACT 5

/*!
 * @brief A file that fits the prefetch is read whole by a read at offset 0
 *
 * The prefetch is a quantum where the mount sets none.
 *
 * @param[in] how  AT_START, OF_ONE, ELSEWHERE, RAISED, LONGER or EXACT
 * @returns 0, or the number of the step that failed
 */
static int utest_a_short_file_is_read_whole(int how)
{
    const int alone = how == ELSEWHERE || how == LONGER;
    const size_t length = how == RAISED || how == LONGER ? 3 * QUANTUM
                          : how == EXACT ? QUANTUM : 40000;
    const unsigned int requests = how == RAISED ? 3 : 1;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t upto = 0;
    uint64_t most = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_data_len = length;

    if (start(&fake, how == OF_ONE ? 1 : 4) != 0) {
        return 1;
    }

    if (how == RAISED) {
        fake.volume.prefetch = 4;
    }

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (!reads_its_bytes(&fake, fp, how == ELSEWHERE ? 16384 : 0,
                                16384)
               || !afp_fake_server_count_becomes(&fake, afpReadExt, requests)) {
        ret = 3;
    }

    asked_at(&fake, 0, &upto, &most);

    /* The requests reach a byte past the file, unless the last is a quantum. */
    if (ret == 0 && !alone && upto != length + (length % QUANTUM != 0)) {
        ret = 4;
    } else if (ret == 0 && most != (alone ? 16384U
                                    : length % QUANTUM ? length + 1
                                    : QUANTUM)) {
        ret = 5;
    }

    for (size_t at = 16384; ret == 0 && !alone && at < length;
            at += 16384) {
        const size_t rest = length - at;

        if (!reads_its_bytes(&fake, fp, at, rest < 16384 ? rest : 16384)) {
            ret = 6;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpReadExt) != requests) {
        ret = 8;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A volume set to the most reads keeps that many on their way
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_most_reads_are_kept_on_their_way(void)
{
    const size_t small = 4096;
    const size_t length = 100 * small;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t out = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_data_len = length;

    if (start(&fake, AFP_READAHEAD_MAX) != 0) {
        return 1;
    }

    fake.server->quantum = (unsigned int) small;
    fake.volume.prefetch = AFP_PREFETCH_MAX;

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (!reads_its_bytes(&fake, fp, 0, small)) {
        ret = 3;
    } else {
        pthread_mutex_lock(&fake.server->send_mutex);
        out = fake.server->stats.commands[afpReadExt];
        pthread_mutex_unlock(&fake.server->send_mutex);
    }

    /* The first read's quanta fill the count. */
    if (ret == 0 && out != AFP_READAHEAD_MAX) {
        ret = 4;
    }

    for (size_t at = small; ret == 0 && at < length; at += small) {
        if (!reads_its_bytes(&fake, fp, at, small)) {
            ret = 5;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 6;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A program that reads the start of a file asks for no more
 *
 * For a program at a file's start the kernel reads 16 KiB, then 32 KiB.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reading_the_start_asks_for_no_more(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int third;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (!reads_its_bytes(&fake, fp, 0, 16384)
               || !reads_its_bytes(&fake, fp, 16384, 32768)
               || !reads_its_bytes(&fake, fp, 49152, 32768)) {
        ret = 3;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    third = afp_fake_server_request_of(&fake, afpReadExt, 2);

    /* The third request asks for the read's 32 KiB, not for a quantum. */
    if (ret == 0 && (afp_fake_server_count(&fake, afpReadExt) != 3
                     || afp_fake_server_value_of(&fake, third, 12) != 32768)) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

#ifdef O_DIRECT
/*!
 * @brief A fork opened with O_DIRECT reads as it is asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_direct_reads_read_no_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY | O_DIRECT, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 4)) {
        ret = 3;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpReadExt) != 4) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}
#endif

/*!
 * @brief A read at the end a window's reads saw asks the server again
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_at_the_end_asks_the_server(void)
{
    static char buf[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_data_len = 3 * QUANTUM;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 3)) {
        ret = 3;
    }

    if (ret == 0 && (ml_read(&fake.volume, buf, sizeof(buf), 3 * QUANTUM, fp,
                             &eof) != 0 || !eof)) {
        ret = 4;
    }

    fake.file_data_len = 4 * QUANTUM;

    if (ret == 0 && !reads_its_bytes(&fake, fp, 3 * QUANTUM, QUANTUM)) {
        ret = 5;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 6;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read ahead that does not go out leaves each read its own bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_ahead_that_fails_keeps_the_bytes_right(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (size_t i = 0; ret == 0 && i < 13; i++) {
        if (i == 5) {
            /* The read's bytes reach the window before the session sleeps. */
            if (!all_answered(&fake)) {
                ret = 5;
            }

            fake.server->connect_state = SERVER_STATE_DISCONNECTED;
            afp_server_set_suspended(fake.server, 1);
        }

        if (!reads_its_bytes(&fake, fp, i * QUANTUM, QUANTUM)) {
            ret = 100 + (int) i;
        }

        if (i == 5) {
            fake.server->connect_state = SERVER_STATE_CONNECTED;
            afp_server_set_suspended(fake.server, 0);
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 3;
    }

    if (ret == 0 && !afp_fake_server_queued_becomes(&fake, 0)) {
        ret = 4;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A quantum the server refuses ahead is the reader's to ask for
 *
 * The refusal stands for a lock on part of the quantum, not on its first 4 KiB.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_quantum_is_the_readers(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The fourth FPReadExt is the window's at 192 KiB, ahead of the reads. */
    fake.refuse = afpReadExt;
    fake.refuse_skip = 3;
    fake.refusal = kFPLockErr;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 3)) {
        ret = 3;
    }

    if (ret == 0 && (!reads_its_bytes(&fake, fp, 3 * QUANTUM, 4096)
                     || asked_at(&fake, 3 * QUANTUM, NULL, NULL) != 2)) {
        ret = 4;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 5;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A look at the file that fails closes the window
 *
 * A read after more than a second away looks at the file. A read whose look
 * fails is not one of the reads in a row that open a window.
 *
 * @param[in] again  whether the read is made again, or the reads go on
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_look_closes_the_window(int again)
{
    const struct timespec stays_away = { 1, 200 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The lookup before the open is answered, the look is not. */
    fake.refuse = afpGetFileDirParms;
    fake.refuse_skip = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 4)) {
        ret = 3;
    }

    if (ret == 0 && (!asked_before(&fake, 4 * QUANTUM)
                     || !all_answered(&fake))) {
        ret = 4;
    }

    nanosleep(&stays_away, NULL);

    /* Reads of 32 KiB: only a run of them opens a window. */
    if (ret == 0 && (!reads_its_bytes(&fake, fp, 4 * QUANTUM, QUANTUM / 2)
                     || afp_fake_server_count(&fake, afpGetFileDirParms) != 2
                     || asked_at(&fake, 4 * QUANTUM, NULL, NULL) != 2)) {
        ret = 5;
    }

    for (size_t i = 0; ret == 0 && i < 2; i++) {
        size_t at = again ? 8 : 9 + i;

        if (!reads_its_bytes(&fake, fp, at * (QUANTUM / 2), QUANTUM / 2)) {
            ret = 6;
        }
    }

    /* A window would leave the reads it asked for ahead on the queue. */
    if (ret == 0 && !afp_fake_server_queued_becomes(&fake, 0)) {
        ret = 7;
    }

    /* The close's answer comes after every request written before it. */
    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 8;
    }

    if (ret == 0 && (asked_at(&fake, 4 * QUANTUM, NULL, NULL)
                     != (again ? 4U : 2U)
                     || asked_at(&fake, 6 * QUANTUM, NULL, NULL) != 1)) {
        ret = 9;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/* What a look finds at the fork's name in place of the fork's file */
#define ANOTHER 0
#define NOTHING 1
#define FOLDER 2

/*!
 * @brief Set what the server's next look at the fork's name finds
 *
 * @param[in,out] fake   the fake server
 * @param[in]     what   ANOTHER, NOTHING or FOLDER
 * @param[in]     look   which look after the lookup before the open, from 1
 * @param[in]     there  whether the look finds the fork's file
 */
static void name_holds(struct afp_fake_server *fake, int what,
                       unsigned int look, int there)
{
    if (what == ANOTHER) {
        fake->params_cnid = there ? 7 : 1001;
    } else if (what == NOTHING) {
        /* The one request refused is the look. */
        fake->refuse_skip = (uint8_t) look;
    } else if (!there) {
        fake->params_dirs |= (uint16_t)(1U << look);
    }
}

/*!
 * @brief Only two looks in a row that miss the fork's file end its reads ahead
 *
 * A read after more than a second away looks at the fork's name.
 *
 * @param[in] what  ANOTHER, NOTHING or FOLDER
 * @param[in] back  whether the second look finds the fork's file
 * @returns 0, or the number of the step that failed
 */
static int utest_looks_without_the_file_end_the_reads_ahead(int what,
                                                            int back)
{
    const struct timespec stays_away = { 1, 200 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    /* The lookup before the open is answered. */
    if (what == NOTHING) {
        fake.refuse = afpGetFileDirParms;
        fake.refuse_skip = UINT8_MAX;
        fake.refusal = kFPObjectNotFound;
    }

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 3)) {
        ret = 3;
    }

    if (ret == 0 && (!asked_before(&fake, 3 * QUANTUM)
                     || !asked_before(&fake, 4 * QUANTUM)
                     || !all_answered(&fake))) {
        ret = 4;
    }

    /* The name answers otherwise, at the time and length the reader knew. */
    memset(file + 3 * QUANTUM, 0xab, sizeof(file) - 3 * QUANTUM);
    name_holds(&fake, what, 1, 0);
    nanosleep(&stays_away, NULL);

    /* The read after the look goes alone; the next opens a window again. */
    if (ret == 0 && !reads_quanta(&fake, fp, 3, 7)) {
        ret = 5;
    }

    /* After one such look the fork reads ahead again. */
    if (ret == 0 && (!asked_before(&fake, 7 * QUANTUM)
                     || !all_answered(&fake))) {
        ret = 6;
    }

    name_holds(&fake, what, 2, back);
    nanosleep(&stays_away, NULL);

    if (ret == 0 && !reads_quanta(&fake, fp, 7, back ? 9 : 13)) {
        ret = 7;
    }

    /* A window would have asked beyond the last read. */
    if (ret == 0 && !back
            && (!afp_fake_server_queued_becomes(&fake, 0)
                || asked_at(&fake, 13 * QUANTUM, NULL, NULL) != 0)) {
        ret = 8;
    }

    /* The window served the two reads and asked on. */
    if (ret == 0 && back && (!asked_before(&fake, 10 * QUANTUM)
                             || !all_answered(&fake))) {
        ret = 9;
    }

    /* A third look without the file is the first in a row again. */
    if (back) {
        name_holds(&fake, what, 3, 0);
        nanosleep(&stays_away, NULL);

        if (ret == 0 && !reads_quanta(&fake, fp, 9, 13)) {
            ret = 10;
        }

        if (ret == 0 && !asked_before(&fake, 14 * QUANTUM)) {
            ret = 11;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 12;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read after a failed read of the caller's own opens no window
 *
 * Reads of 32 KiB: only a run of them opens a window.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_after_one_that_failed_opens_no_window(void)
{
    static char buf[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The first read is answered, the second is not. */
    fake.refuse = afpReadExt;
    fake.refuse_skip = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (!reads_its_bytes(&fake, fp, 0, QUANTUM / 2)) {
        ret = 3;
    } else if (ml_read(&fake.volume, buf, QUANTUM / 2, QUANTUM / 2, fp,
                       &eof) >= 0) {
        ret = 4;
    } else if (!reads_its_bytes(&fake, fp, QUANTUM, QUANTUM / 2)) {
        ret = 5;
    } else if (!afp_fake_server_queued_becomes(&fake, 0)
               || asked_at(&fake, 2 * QUANTUM, NULL, NULL) != 0) {
        ret = 6;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/* A fork's close made on a thread of its own */
struct close_call {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;
    int result;     /*!< what the close returned */
};

/*!
 * @brief Close a call's fork
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *close_fork_call(void *arg)
{
    struct close_call *c = arg;
    c->result = ml_close(&c->fake->volume, c->fp);
    return NULL;
}

/*!
 * @brief A fork's close gives up the reads asked for ahead
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_gives_the_reads_up(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct close_call closing;
    pthread_t close_thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&closing, 0, sizeof(closing));
    /* The fourth FPReadExt is the window's at 192 KiB, ahead of the reads. */
    fake.hold = afpReadExt;
    fake.hold_skip = 3;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, fp, 0, 3)) {
        ret = 3;
    }

    closing.fake = &fake;
    closing.fp = fp;

    if (ret == 0 && (afp_fake_server_wait_held(&fake) != 0
                     || pthread_create(&close_thread, NULL, close_fork_call,
                                       &closing) != 0)) {
        ret = 4;
    }

    if (ret == 0) {
        if (!alone_queued(&fake, afpCloseFork)) {
            ret = 5;
        }

        afp_fake_server_release(&fake);
        pthread_join(close_thread, NULL);

        if (ret == 0 && closing.result != 0) {
            ret = 6;
        }
    } else {
        afp_fake_server_release(&fake);

        if (fp != NULL) {
            ml_close(&fake.volume, fp);
        }
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write to the file ends the windows that read it ahead
 *
 * A fork opened with O_SYNC waits for the server, one without writes behind.
 * On an Apple server the reader's read first flushes the fork that wrote.
 *
 * @param[in] flags  the writing fork's open flags
 * @param[in] apple  1 for an Apple server
 * @param[in] name   the writer's path: the reader's, or another spelling of it
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_ends_the_windows(int flags, int apple,
                                          const char *name)
{
    static unsigned char written[16 * QUANTUM];
    static const char data[] = "written through another fork";
    char buf[sizeof(data)];
    struct afp_fake_server fake;
    struct afp_file_info *reader = NULL;
    struct afp_file_info *writer = NULL;
    int eof = 0;
    int ret = 0;
    int wrote;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The server reads the file from where it writes it. */
    memcpy(written, file, sizeof(written));
    fake.file_data = written;
    fake.written = written;
    fake.written_room = sizeof(written);

    if (apple) {
        snprintf(fake.server->machine_type, sizeof(fake.server->machine_type),
                 "Mac mini");
        afp_server_identify(fake.server);
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &reader) != 0
            || ml_open(&fake.volume, name, flags, &writer) != 0) {
        ret = 2;
    }

    if (ret == 0 && !reads_quanta(&fake, reader, 0, 4)) {
        ret = 3;
    }

    if (ret == 0 && ml_write(&fake.volume, data, sizeof(data), 5 * QUANTUM, 0,
                             writer) != (int) sizeof(data)) {
        ret = 4;
    } else if (ret == 0 && (ml_read(&fake.volume, buf, sizeof(buf),
                                    5 * QUANTUM, reader, &eof)
                            != (int) sizeof(buf)
                            || memcmp(buf, data, sizeof(data)) != 0)) {
        ret = 5;
    }

    wrote = afp_fake_server_request_of(&fake, afpWriteExt, 0);

    if (ret == 0 && apple
            && (wrote < 0
                || afp_fake_server_request_of(&fake, afpFlushFork, 0)
                < wrote)) {
        ret = 6;
    }

    if (writer != NULL && ml_close(&fake.volume, writer) != 0 && ret == 0) {
        ret = 7;
    }

    if (reader != NULL && ml_close(&fake.volume, reader) != 0 && ret == 0) {
        ret = 8;
    }

    free(reader);
    free(writer);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief An exchange or a rename onto a file's name ends both files' windows
 *
 * The mount sends a rename onto a file's name as an exchange.
 *
 * @param[in] how  0 for an exchange, 1 for a rename, 2 for one left unanswered
 * @returns 0, or the number of the step that failed
 */
static int utest_an_exchange_ends_the_windows(int how)
{
    struct afp_fake_server fake;
    struct afp_file_info *one = NULL;
    struct afp_file_info *other = NULL;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The two names hold two files, each fork with a number of its own. */
    fake.cnid_by_name = 1;
    fake.number_forks = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* Shown first: a look that finds them unchanged leaves their windows. */
    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_getattr(&fake.volume, "/g", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &one) != 0
            || ml_open(&fake.volume, "/g", O_RDONLY, &other) != 0) {
        ret = 2;
    }

    if (ret == 0 && (!reads_quanta(&fake, one, 0, 3)
                     || !reads_quanta(&fake, other, 0, 3))) {
        ret = 3;
    }

    /* Each reader's window holds the quanta after it. */
    if (ret == 0 && (!asked_times(&fake, 3 * QUANTUM, 2)
                     || !asked_times(&fake, 4 * QUANTUM, 2)
                     || !all_answered(&fake))) {
        ret = 4;
    }

    memset(file + 3 * QUANTUM, 0xab, sizeof(file) - 3 * QUANTUM);

    if (how == 2) {
        fake.hold = afpExchangeFiles;
        fake.server->dsi_default_timeout = 1;
    }

    if (ret == 0 && how == 0
            && ml_exchange(&fake.volume, "/f", "/g") != 0) {
        ret = 5;
    } else if (ret == 0 && how != 0
               && (ml_rename(&fake.volume, "/g", "/f") != 0) != (how == 2)) {
        ret = 5;
    }

    /* The server answers the exchange it kept back, and goes on. */
    afp_fake_server_release(&fake);

    if (ret == 0 && !reads_quanta(&fake, one, 3, 5)) {
        ret = 6;
    }

    if (ret == 0 && !reads_quanta(&fake, other, 3, 5)) {
        ret = 7;
    }

    if (one != NULL && ml_close(&fake.volume, one) != 0 && ret == 0) {
        ret = 8;
    }

    if (other != NULL && ml_close(&fake.volume, other) != 0 && ret == 0) {
        ret = 9;
    }

    free(one);
    free(other);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window's first request follows the flush an Apple server needs
 *
 * @param[in] late   1 for a reader opened after the write, 0 for one before it
 * @param[in] large  1 for a read of 64 KiB, 0 for a file read whole
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_follows_the_flush(int late, int large)
{
    static unsigned char written[16 * QUANTUM];
    static const char data[] = "written through another fork";
    static char buf[QUANTUM];
    const size_t size = large ? sizeof(buf) : 16384;
    struct afp_fake_server fake;
    struct afp_file_info *reader = NULL;
    struct afp_file_info *writer = NULL;
    struct stat st;
    int eof = 0;
    int ret = 0;
    int wrote;
    int flushed;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;
    fake.file_data_len = large ? sizeof(written) : 40000;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The server reads the file from where it writes it. */
    memcpy(written, file, sizeof(written));
    fake.file_data = written;
    fake.written = written;
    fake.written_room = sizeof(written);
    snprintf(fake.server->machine_type, sizeof(fake.server->machine_type),
             "Mac mini");
    afp_server_identify(fake.server);

    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || (!late && ml_open(&fake.volume, "/f", O_RDONLY, &reader) != 0)
            || ml_open(&fake.volume, "/f", O_WRONLY, &writer) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 100, 0, writer)
               != (int) sizeof(data)) {
        ret = 3;
    } else if (late && (ml_getattr(&fake.volume, "/f", &st) != 0
                        || ml_open(&fake.volume, "/f", O_RDONLY, &reader)
                        != 0)) {
        ret = 4;
    } else if (ml_read(&fake.volume, buf, size, 0, reader, &eof) != (int) size
               || memcmp(buf + 100, data, sizeof(data)) != 0) {
        ret = 5;
    }

    wrote = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    flushed = afp_fake_server_request_of(&fake, afpFlushFork, 0);

    if (ret == 0 && (wrote < 0 || flushed < wrote
                     || afp_fake_server_request_of(&fake, afpReadExt, 0)
                     < flushed)) {
        ret = 6;
    }

    /* The file read whole is one request; the large read's window, four. */
    if (ret == 0 && !afp_fake_server_count_becomes(&fake, afpReadExt,
                                                   large ? 4 : 1)) {
        ret = 7;
    }

    if (writer != NULL && ml_close(&fake.volume, writer) != 0 && ret == 0) {
        ret = 8;
    }

    if (reader != NULL && ml_close(&fake.volume, reader) != 0 && ret == 0) {
        ret = 9;
    }

    free(reader);
    free(writer);
    afp_fake_server_stop(&fake);
    return ret;
}

/* A write of a few bytes made on a thread of its own */
struct write_call {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;
    int result;     /*!< what the write returned */
    int returned;   /*!< whether it has */
};

/*!
 * @brief Write a call's bytes at the file's start
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *write_start(void *arg)
{
    static const char data[100];
    struct write_call *c = arg;
    c->result = ml_write(&c->fake->volume, data, sizeof(data), 0, 0, c->fp);
    __atomic_store_n(&c->returned, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* A read made on a thread of its own */
struct read_call {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;
    size_t offset;
    size_t size;    /*!< the bytes it reads, or 0 for a quantum */
    int result;     /*!< what the read returned */
    int right;      /*!< whether it returned the file's bytes */
    struct timespec returned; /*!< when it returned, on the monotonic clock */
    char buf[QUANTUM];  /*!< receives the bytes */
};

/*!
 * @brief Read a call's bytes into its own buffer
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *read_quantum(void *arg)
{
    struct read_call *c = arg;
    const size_t size = c->size ? c->size : QUANTUM;
    int eof = 0;
    c->result = ml_read(&c->fake->volume, c->buf, size, (off_t) c->offset,
                        c->fp, &eof);
    c->right = c->result == (int) size
               && memcmp(c->buf, file + c->offset, size) == 0;
    clock_gettime(CLOCK_MONOTONIC, &c->returned);
    return NULL;
}

/*!
 * @brief A file longer than the prefetch opens its window with four quanta
 *
 * The other three are asked for while the reply to the first is held.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_longer_files_window_opens_with_four_quanta(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct read_call reading;
    pthread_t read_thread;
    struct stat st;
    uint64_t upto = 0;
    uint64_t most = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&reading, 0, sizeof(reading));
    /* The first FPReadExt waits aside; those after it are answered. */
    fake.hold = afpReadExt;
    fake.hold_aside = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The stat shows 16 quanta, more than the prefetch of one quantum. */
    if (ml_getattr(&fake.volume, "/f", &st) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    reading.fake = &fake;
    reading.fp = fp;

    if (ret == 0
            && pthread_create(&read_thread, NULL, read_quantum, &reading)
            != 0) {
        ret = 3;
    } else if (ret == 0) {
        if (afp_fake_server_wait_held(&fake) != 0
                || !afp_fake_server_count_becomes(&fake, afpReadExt, 4)
                || asked_at(&fake, 3 * QUANTUM, &upto, &most) != 1
                || most != QUANTUM || upto != 4 * QUANTUM) {
            ret = 4;
        }

        afp_fake_server_release(&fake);
        pthread_join(read_thread, NULL);

        if (ret == 0 && !reading.right) {
            ret = 5;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 6;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpReadExt) != 4) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A failed read of the caller's own waits for no read in the window
 *
 * Reads of 32 KiB: only a run of them opens a window.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_read_waits_for_no_reader(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct read_call failing;
    struct read_call waiting;
    pthread_t fails;
    pthread_t waits;
    int64_t apart_ms;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&failing, 0, sizeof(failing));
    memset(&waiting, 0, sizeof(waiting));
    /* The second read, held, is refused; answers from it on come 1 s apart. */
    fake.hold = afpReadExt;
    fake.hold_skip = 1;
    fake.hold_pace_ms = 1000;
    fake.refuse = afpReadExt;
    fake.refuse_skip = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0
            || !reads_its_bytes(&fake, fp, 0, QUANTUM / 2)) {
        ret = 2;
    }

    failing.fake = &fake;
    failing.fp = fp;
    failing.offset = QUANTUM / 2;
    failing.size = QUANTUM / 2;
    waiting.fake = &fake;
    waiting.fp = fp;
    waiting.offset = QUANTUM;

    if (ret == 0 && pthread_create(&fails, NULL, read_quantum, &failing) != 0) {
        ret = 3;
    } else if (ret == 0) {
        if (afp_fake_server_wait_held(&fake) != 0
                || pthread_create(&waits, NULL, read_quantum, &waiting) != 0) {
            ret = 4;
        } else {
            /* The window's four reads are queued behind the read held. */
            if (!afp_fake_server_queued_becomes(&fake, 5)) {
                ret = 5;
            }

            afp_fake_server_release(&fake);
            pthread_join(waits, NULL);
        }

        afp_fake_server_release(&fake);
        pthread_join(fails, NULL);
        apart_ms = (int64_t)(waiting.returned.tv_sec
                             - failing.returned.tv_sec) * 1000
                   + (waiting.returned.tv_nsec - failing.returned.tv_nsec)
                   / 1000000;

        if (ret == 0 && (failing.result >= 0 || !waiting.right
                         || apart_ms < 500)) {
            ret = 6;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Open the file under a quantum of 16 KiB and read nine quanta in a row
 *
 * @param[in,out] fake  the fake server, started
 * @param[in]     wait  the session's wait for a reply, in seconds
 * @param[out]    fp    receives the open fork
 * @returns 0, 2 for an open that failed, or 3 for a read that did
 */
static int open_a_window(struct afp_fake_server *fake, int wait,
                         struct afp_file_info **fp)
{
    const size_t quantum = 16384;
    fake->server->quantum = (unsigned int) quantum;
    fake->server->dsi_default_timeout = wait;

    if (ml_open(&fake->volume, "/f", O_RDONLY, fp) != 0) {
        return 2;
    }

    /* The fifth read, after 64 KiB in a row, opens the window. */
    for (size_t i = 0; i < 9; i++) {
        if (!reads_its_bytes(fake, *fp, i * quantum, quantum)) {
            return 3;
        }
    }

    return 0;
}

/*!
 * @brief A window whose reads go unanswered fails its reader after one wait
 *
 * The read spans the last quantum answered and the first that is not.
 *
 * @param[in] away  1 for a reader that stays away, 0 for one that reads on
 * @returns 0, or the number of the step that failed
 */
static int utest_unanswered_window_fails_after_one_wait(int away)
{
    /* A read of 16 KiB waits the session's two seconds, no more. */
    const size_t quantum = 16384;
    const struct timespec stay = { 1, 200 * 1000 * 1000 };
    static char buf[2 * 16384];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct timespec from;
    struct timespec to;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The reader's own four reads and the window's first eight are answered. */
    fake.hold = afpReadExt;
    fake.hold_skip = 12;

    if (start(&fake, 8) != 0) {
        return 1;
    }

    ret = open_a_window(&fake, 2, &fp);

    /* The window's bytes are more than a second old: the read looks. */
    if (away) {
        nanosleep(&stay, NULL);
    }

    clock_gettime(CLOCK_MONOTONIC, &from);

    if (ret == 0 && ml_read(&fake.volume, buf, 2 * quantum,
                            (off_t)(11 * quantum), fp, &eof) != -EIO) {
        ret = 4;
    }

    clock_gettime(CLOCK_MONOTONIC, &to);

    /* One wait of the session's two seconds, not one for each request. */
    if (ret == 0 && (int64_t)(to.tv_sec - from.tv_sec) * 1000
            + (to.tv_nsec - from.tv_nsec) / 1000000 >= 3500) {
        ret = 9;
    }

    /* The window gave its other reads up. */
    if (ret == 0 && !afp_fake_server_queued_becomes(&fake, 0)) {
        ret = 5;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !reads_its_bytes(&fake, fp, 12 * quantum, quantum)) {
        ret = 6;
    }

    /* The close's answer comes after every request written before it. */
    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    /* The window asked once for each, the reader again after the release. */
    if (ret == 0 && (asked_at(&fake, 11 * quantum, NULL, NULL) != 1
                     || asked_at(&fake, 12 * quantum, NULL, NULL) != 2
                     || asked_at(&fake, 13 * quantum, NULL, NULL) != 1)) {
        ret = 8;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Count the reads and the looks at a file that a session has written
 *
 * @param[in,out] fake  the fake server
 * @returns the count of its FPReadExt and FPGetFileDirParms frames
 */
static uint64_t written_of(struct afp_fake_server *fake)
{
    uint64_t n;
    /* A frame's sender counts it with the send lock. */
    pthread_mutex_lock(&fake->server->send_mutex);
    n = fake->server->stats.commands[afpReadExt]
        + fake->server->stats.commands[afpGetFileDirParms];
    pthread_mutex_unlock(&fake->server->send_mutex);
    return n;
}

/*!
 * @brief A reader that waits for another reader of its fork fails with it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reader_that_waits_for_another_fails_with_it(void)
{
    const size_t quantum = 16384;
    const struct timespec step = { 0, 5 * 1000 * 1000 };
    static char buf[16384];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct read_call first;
    pthread_t reader;
    uint64_t written = 0;
    int started = 0;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&first, 0, sizeof(first));
    /* The reader's own four reads and the window's first eight are answered. */
    fake.hold = afpReadExt;
    fake.hold_skip = 12;

    if (start(&fake, 8) != 0) {
        return 1;
    }

    /* A slow machine comes to the second read within three seconds. */
    ret = open_a_window(&fake, 3, &fp);
    /* The quantum after the last one answered is the one it waits for. */
    first.fake = &fake;
    first.fp = fp;
    first.offset = 11 * quantum;

    if (ret == 0) {
        written = written_of(&fake);
    }

    if (ret == 0 && pthread_create(&reader, NULL, read_quantum, &first) != 0) {
        ret = 4;
    }

    started = ret == 0;

    /* A frame shows the first reader holds the window's lock for its wait. */
    for (int i = 0; started && i < 400 && written_of(&fake) == written;
            i++) {
        nanosleep(&step, NULL);
    }

    if (started && written_of(&fake) == written) {
        ret = 5;
    }

    if (ret == 0 && ml_read(&fake.volume, buf, quantum,
                            (off_t)(13 * quantum), fp, &eof) != -EIO) {
        ret = 6;
    }

    if (started) {
        pthread_join(reader, NULL);
    }

    if (ret == 0 && first.result != -EIO) {
        ret = 7;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !reads_its_bytes(&fake, fp, 12 * quantum, quantum)) {
        ret = 8;
    }

    /* The close's answer comes after every request written before it. */
    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 9;
    }

    /* The window asked for the second reader's quantum, and it did not. */
    if (ret == 0 && asked_at(&fake, 13 * quantum, NULL, NULL) != 1) {
        ret = 10;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write to a file waits for no reader of it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_waits_for_no_reader(void)
{
    const struct timespec step = { 0, 5 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *reader = NULL;
    struct afp_file_info *writer = NULL;
    struct read_call reading;
    struct write_call writing;
    pthread_t read_thread;
    pthread_t write_thread;
    uint64_t written = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&reading, 0, sizeof(reading));
    memset(&writing, 0, sizeof(writing));
    fake.number_forks = 1;
    /* The read at 128 KiB is set aside, and later requests answered. */
    fake.hold = afpReadExt;
    fake.hold_skip = 2;
    fake.hold_aside = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_RDONLY, &reader) != 0
            || ml_open(&fake.volume, "/f", O_WRONLY | O_SYNC, &writer) != 0) {
        ret = 2;
    } else if (!reads_its_bytes(&fake, reader, 0, QUANTUM)
               || !reads_its_bytes(&fake, reader, QUANTUM, QUANTUM)) {
        ret = 3;
    }

    reading.fake = &fake;
    reading.fp = reader;
    reading.offset = 2 * QUANTUM;
    writing.fake = &fake;
    writing.fp = writer;

    if (ret == 0) {
        written = written_of(&fake);
    }

    if (ret == 0
            && pthread_create(&read_thread, NULL, read_quantum, &reading)
            != 0) {
        ret = 4;
    } else if (ret == 0) {
        /* The reader's refill shows it holds its window for the wait. */
        for (int waited = 0; waited < 2000 && written_of(&fake) == written;
                waited += 5) {
            nanosleep(&step, NULL);
        }

        if (afp_fake_server_wait_held(&fake) != 0
                || written_of(&fake) == written
                || pthread_create(&write_thread, NULL, write_start,
                                  &writing) != 0) {
            ret = 5;
        } else {
            for (int waited = 0; waited < 2000
                    && !__atomic_load_n(&writing.returned, __ATOMIC_ACQUIRE);
                    waited += 5) {
                nanosleep(&step, NULL);
            }

            if (!__atomic_load_n(&writing.returned, __ATOMIC_ACQUIRE)) {
                ret = 6;
            }

            afp_fake_server_release(&fake);
            pthread_join(write_thread, NULL);

            if (ret == 0 && writing.result != 100) {
                ret = 7;
            }
        }

        afp_fake_server_release(&fake);
        pthread_join(read_thread, NULL);

        if (ret == 0 && !reading.right) {
            ret = 8;
        }
    }

    if (writer != NULL && ml_close(&fake.volume, writer) != 0 && ret == 0) {
        ret = 9;
    }

    if (reader != NULL && ml_close(&fake.volume, reader) != 0 && ret == 0) {
        ret = 10;
    }

    free(reader);
    free(writer);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read ahead the server's replay cache has no place for is not asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_full_replay_cache_asks_for_less(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct read_call reading;
    pthread_t read_thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&reading, 0, sizeof(reading));
    /* The window's first read is held: no reply frees a place. */
    fake.hold = afpReadExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->supports_replay_cache = 1;
    fake.server->replay_cache_size = 2;

    if (ml_open(&fake.volume, "/f", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    reading.fake = &fake;
    reading.fp = fp;

    if (ret == 0
            && pthread_create(&read_thread, NULL, read_quantum, &reading)
            != 0) {
        ret = 4;
    } else if (ret == 0) {
        if (afp_fake_server_wait_held(&fake) != 0) {
            ret = 5;
        }

        /* Of the window's four quanta, the cache took two. */
        if (ret == 0 && (!afp_fake_server_refused_for_room(&fake)
                         || !afp_fake_server_queued_becomes(&fake, 2))) {
            ret = 6;
        }

        afp_fake_server_release(&fake);
        pthread_join(read_thread, NULL);

        if (ret == 0 && !reading.right) {
            ret = 7;
        }
    }

    for (size_t i = 1; ret == 0 && i < 8; i++) {
        if (!reads_its_bytes(&fake, fp, i * QUANTUM, QUANTUM)) {
            ret = 10 + (int) i;
        }
    }

    afp_fake_server_release(&fake);

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 8;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/* A fresh look at the file made on a thread of its own */
struct stat_call {
    struct afp_fake_server *fake;
    int result;     /*!< what the look returned */
};

/*!
 * @brief Ask the server about the file
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *stat_fresh(void *arg)
{
    struct stat_call *c = arg;
    struct stat st;
    c->result = ml_getattr_fresh(&c->fake->volume, "/f", &st);
    return NULL;
}

/*!
 * @brief Find a queued request of a command that has its deadline
 *
 * @param[in,out] fake      the fake server
 * @param[in]     command   the AFP command
 * @param[out]    deadline  receives the request's deadline
 * @returns 1 with a request found, 0 without one
 */
static int deadline_of(struct afp_fake_server *fake, uint8_t command,
                       struct timespec *deadline)
{
    int found = 0;
    pthread_mutex_lock(&fake->server->request_queue_mutex);

    for (const struct dsi_request *p = fake->server->command_requests;
            p && !found; p = p->next) {
        if (p->subcommand == command && p->deadline.tv_sec != 0) {
            *deadline = p->deadline;
            found = 1;
        }
    }

    pthread_mutex_unlock(&fake->server->request_queue_mutex);
    return found;
}

/*!
 * @brief A request written past an idle read's deadline has its own wait
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_request_after_an_idle_reads_time_has_its_own_wait(void)
{
    const struct timespec step = { 0, 5 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat_call looking;
    struct timespec deadline = { 0, 0 };
    struct timespec before;
    struct timespec now;
    pthread_t stat_thread;
    int found = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&looking, 0, sizeof(looking));
    /* The one read ahead, the tenth FPReadExt, is held. */
    fake.hold = afpReadExt;
    fake.hold_skip = 9;

    if (start(&fake, 2) != 0) {
        return 1;
    }

    ret = open_a_window(&fake, 1, &fp);

    if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    }

    /* The reader stays away until the read's deadline has passed. */
    for (int waited = 0; ret == 0 && waited < 4000; waited += 5) {
        if (!deadline_of(&fake, afpReadExt, &deadline)) {
            ret = 5;
        }

        clock_gettime(CLOCK_REALTIME, &now);

        if (now.tv_sec > deadline.tv_sec) {
            break;
        }

        nanosleep(&step, NULL);
    }

    looking.fake = &fake;
    /* The look is written between this reading of the clock and the next. */
    clock_gettime(CLOCK_REALTIME, &before);

    if (ret == 0
            && pthread_create(&stat_thread, NULL, stat_fresh, &looking) != 0) {
        ret = 6;
    } else if (ret == 0) {
        for (int waited = 0; !found && waited < 2000; waited += 5) {
            found = deadline_of(&fake, afpGetFileDirParms, &deadline);
            nanosleep(&step, NULL);
        }

        clock_gettime(CLOCK_REALTIME, &now);

        /* A second from its write, which lies between the clock readings. */
        if (!found || deadline.tv_sec > now.tv_sec + 1
                || (deadline.tv_sec == now.tv_sec + 1
                    && deadline.tv_nsec > now.tv_nsec)
                || (deadline.tv_sec - before.tv_sec) * 1000
                + (deadline.tv_nsec - before.tv_nsec) / 1000000 < 900) {
            ret = 7;
        }

        afp_fake_server_release(&fake);
        pthread_join(stat_thread, NULL);
    }

    afp_fake_server_release(&fake);

    if (fp != NULL) {
        ml_close(&fake.volume, fp);
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Give the ID of the request queued last
 *
 * @param[in,out] fake  the fake server
 * @returns the ID, or 0 for an empty queue
 */
static unsigned short newest_queued(struct afp_fake_server *fake)
{
    unsigned short id = 0;
    pthread_mutex_lock(&fake->server->request_queue_mutex);

    for (const struct dsi_request *p = fake->server->command_requests; p;
            p = p->next) {
        /* IDs count up and wrap. */
        if (p == fake->server->command_requests
                || (unsigned short)(p->requestid - id) < 0x8000) {
            id = p->requestid;
        }
    }

    pthread_mutex_unlock(&fake->server->request_queue_mutex);
    return id;
}

/*!
 * @brief Find the queue's lone request, of a command, sent after another
 *
 * @param[in,out] fake      the fake server
 * @param[in]     command   the AFP command
 * @param[in]     after     the ID of a request sent before it
 * @param[out]    deadline  receives the request's deadline
 * @returns 1 when the queue holds it alone and it has a deadline, else 0
 */
static int only_queued(struct afp_fake_server *fake, uint8_t command,
                       unsigned short after, struct timespec *deadline)
{
    const struct dsi_request *p;
    int found;
    pthread_mutex_lock(&fake->server->request_queue_mutex);
    p = fake->server->command_requests;
    found = p != NULL && p->next == NULL && p->subcommand == command
            && p->requestid != after
            && (unsigned short)(p->requestid - after) < 0x8000
            && p->deadline.tv_sec != 0;

    if (found) {
        *deadline = p->deadline;
    }

    pthread_mutex_unlock(&fake->server->request_queue_mutex);
    return found;
}

/*!
 * @brief A request behind a closed window's reads waits through their replies
 *
 * Each reply, though it finds no request, restarts the reader's wait of 2 s.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_request_behind_a_closed_window_waits_for_its_reads(void)
{
    const size_t quantum = 16384;
    const struct timespec step = { 0, 5 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct read_call reading;
    struct timespec deadline = { 0, 0 };
    struct timespec now;
    pthread_t read_thread;
    struct timespec before;
    unsigned short last = 0;
    int found = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&reading, 0, sizeof(reading));
    /* The read at 160 KiB is held; answers from it on come 0.45 s apart. */
    fake.hold = afpReadExt;
    fake.hold_skip = 10;
    fake.hold_pace_ms = 450;

    if (start(&fake, 8) != 0) {
        return 1;
    }

    /* Two seconds leave a slow machine room between two replies. */
    ret = open_a_window(&fake, 2, &fp);

    if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    }

    reading.fake = &fake;
    reading.fp = fp;
    reading.offset = 40 * quantum;
    /* A read under 64 KiB: it closes the window and goes alone. */
    reading.size = quantum;
    /* The window's last read: the reader's own request is sent after it. */
    last = newest_queued(&fake);
    /* That request is written between this reading and the next. */
    clock_gettime(CLOCK_REALTIME, &before);

    if (ret == 0
            && pthread_create(&read_thread, NULL, read_quantum, &reading)
            != 0) {
        ret = 5;
    } else if (ret == 0) {
        /* The window's reads have left the queue for the reader's own. */
        for (int waited = 0; !found && waited < 2000; waited += 5) {
            found = only_queued(&fake, afpReadExt, last, &deadline);
            nanosleep(&step, NULL);
        }

        clock_gettime(CLOCK_REALTIME, &now);

        /* Two seconds from its write, however many reads the window gave up. */
        if (!found || deadline.tv_sec > now.tv_sec + 2
                || (deadline.tv_sec - before.tv_sec) * 1000
                + (deadline.tv_nsec - before.tv_nsec) / 1000000 < 1900) {
            ret = 6;
        }

        afp_fake_server_release(&fake);
        pthread_join(read_thread, NULL);

        if (ret == 0 && !reading.right) {
            ret = 7;
        }
    }

    afp_fake_server_release(&fake);

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 8;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Run the checks of the reads on a volume with a window as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    /* A write to a server the test has stopped must fail, not end it. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_reads_in_order_read_ahead(), 0,
             "a fork read in order has its next bytes asked for before it "
             "reads them");
    TEST_int(utest_a_windows_requests_are_quanta(), 0,
             "a window's requests are quanta, from the read that opens it");
    TEST_int(utest_each_reply_read_asks_two_more_quanta(), 0,
             "a window asks two more quanta for each reply read");
    TEST_int(utest_a_window_grows_by_the_replies_read(3), 0,
             "a second read of a reply lets its window ask no more");
    TEST_int(utest_a_window_grows_by_the_replies_read(4), 0,
             "a window asks two more quanta once the next reply is read");
    TEST_int(utest_a_large_read_opens_a_window(), 0,
             "a read of 64 KiB in a file is asked for as a quantum");
    TEST_int(utest_a_read_of_64_kib_opens_a_window(), 0,
             "a read under 64 KiB that continues no run goes as it is, and a "
             "read of 64 KiB opens a window");
    TEST_int(utest_a_longer_files_window_opens_with_four_quanta(), 0,
             "a file longer than the prefetch opens its window with four "
             "quanta, all asked before the first read's reply comes back");
    TEST_int(utest_a_read_of_a_whole_file_opens_no_window(), 0,
             "a read that reaches the length shown opens no window");
    TEST_int(utest_a_window_ends_at_the_length_shown(), 0,
             "a window's last request reaches one byte past the length shown");
    TEST_int(utest_reads_out_of_order_are_served(), 0,
             "reads that reach a fork out of order are served by its window");
    TEST_int(utest_a_window_serves_smaller_reads(), 0,
             "a window serves reads smaller than the ones it asked for");
    TEST_int(utest_a_range_read_twice_keeps_its_request(), 0,
             "a range read twice keeps its request in the window");
    TEST_int(utest_the_most_reads_are_kept_on_their_way(), 0,
             "a volume set to the most reads keeps that many on their way");
    TEST_int(utest_reading_the_start_asks_for_no_more(), 0,
             "a program that reads a file's start asks for no more");
    TEST_int(utest_a_short_file_is_read_whole(AT_START), 0,
             "a file no longer than a quantum is read whole from a read at "
             "its start");
    TEST_int(utest_a_short_file_is_read_whole(OF_ONE), 0,
             "a window of one reads such a file whole in one request");
    TEST_int(utest_a_short_file_is_read_whole(ELSEWHERE), 0,
             "a first read elsewhere in such a file is asked for alone");
    TEST_int(utest_a_short_file_is_read_whole(RAISED), 0,
             "a mount's length for files read whole reaches files of "
             "several quanta");
    TEST_int(utest_a_short_file_is_read_whole(LONGER), 0,
             "the first read of a file longer than the length is asked for "
             "alone");
    TEST_int(utest_a_short_file_is_read_whole(EXACT), 0,
             "a file of exactly the length is read whole");
    TEST_int(utest_a_window_of_one_keeps_one_quantum_on_its_way(), 0,
             "a window of one keeps one quantum on its way");
    TEST_int(utest_the_window_follows_the_file(CHANGED, 0), 0,
             "a window ends once the mount shows the file's time changed");
    TEST_int(utest_the_window_follows_the_file(RESIZED, 0), 0,
             "a window ends once the mount shows the file another length");
    TEST_int(utest_the_window_follows_the_file(0, 0), 0,
             "a stat that shows the file as it was leaves the window");
    TEST_int(utest_the_window_follows_the_file(CHANGED, LISTED), 0,
             "a window ends once a listing shows the file's time changed");
    TEST_int(utest_the_window_follows_the_file(0, LISTED), 0,
             "a listing that shows the file as it was leaves the window");
    TEST_int(utest_the_window_follows_the_file(CHANGED, SPELLED), 0,
             "a window ends once a stat of another spelling of the file's "
             "name shows its time changed");
    TEST_int(utest_the_window_follows_the_file(CHANGED, AWAY), 0,
             "a reader back after more than a second finds another "
             "client's change");
    TEST_int(utest_the_window_follows_the_file(0, AWAY), 0,
             "a reader back after more than a second keeps the window of "
             "a file as it was");
    TEST_int(utest_a_windows_reads_ask_for_the_quantum(), 0,
             "a window's reads ask for the server's quantum");
    TEST_int(utest_a_window_asks_for_the_quantum_of_the_moment(), 0,
             "a window's reads ask for no more than the quantum of the moment");
#ifdef O_DIRECT
    TEST_int(utest_direct_reads_read_no_window(), 0,
             "a fork opened with O_DIRECT reads as it is asked");
#endif
    TEST_int(utest_a_read_at_the_end_asks_the_server(), 0,
             "a read at the end a window saw asks the server again");
    TEST_int(utest_a_read_ahead_that_fails_keeps_the_bytes_right(), 0,
             "a read ahead that does not go out leaves each read its bytes");
    TEST_int(utest_a_refused_quantum_is_the_readers(), 0,
             "a quantum the server refuses ahead is the reader's to ask for");
    TEST_int(utest_a_failed_look_closes_the_window(0), 0,
             "a look at the file that fails closes the window, and the "
             "reads after it open none");
    TEST_int(utest_a_failed_look_closes_the_window(1), 0,
             "a read made again after a look that failed opens no window");
    TEST_int(utest_looks_without_the_file_end_the_reads_ahead(ANOTHER, 0), 0,
             "two looks that find another file at the fork's name end the "
             "fork's reads ahead");
    TEST_int(utest_looks_without_the_file_end_the_reads_ahead(NOTHING, 0), 0,
             "two looks that find nothing at the fork's name end the fork's "
             "reads ahead");
    TEST_int(utest_looks_without_the_file_end_the_reads_ahead(FOLDER, 0), 0,
             "two looks that find a folder at the fork's name end the "
             "fork's reads ahead");
    TEST_int(utest_looks_without_the_file_end_the_reads_ahead(ANOTHER, 1), 0,
             "two looks that find another file at the fork's name, with one "
             "between them that finds its own, leave the fork its reads "
             "ahead");
    TEST_int(utest_a_read_after_one_that_failed_opens_no_window(), 0,
             "a read after a read of the caller's own that failed opens no "
             "window");
    TEST_int(utest_a_failed_read_waits_for_no_reader(), 0,
             "a read of the caller's own that fails returns while another "
             "read of the fork waits in its window");
    TEST_int(utest_a_close_gives_the_reads_up(), 0,
             "a fork's close gives up the reads asked for ahead");
    TEST_int(utest_a_full_replay_cache_asks_for_less(), 0,
             "a read ahead the replay cache has no place for is not asked");
    TEST_int(utest_a_request_after_an_idle_reads_time_has_its_own_wait(), 0,
             "a request written once an idle read's time has passed has its "
             "own wait");
    TEST_int(utest_unanswered_window_fails_after_one_wait(0), 0,
             "a window whose reads go unanswered fails its reader after one "
             "wait");
    TEST_int(utest_unanswered_window_fails_after_one_wait(1), 0,
             "a look that goes unanswered fails its reader after one wait");
    TEST_int(utest_a_reader_that_waits_for_another_fails_with_it(), 0,
             "a reader that waits for another reader of its fork fails with "
             "it");
    TEST_int(utest_a_request_behind_a_closed_window_waits_for_its_reads(), 0,
             "a request behind a window that closed waits while the server "
             "sends the window's reads");
    TEST_int(utest_a_write_waits_for_no_reader(), 0,
             "a write to a file waits for no reader of it");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY | O_SYNC, 0, "/f"), 0,
             "a write that waits for the server ends the file's windows");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY, 0, "/f"), 0,
             "a write behind ends the file's windows");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY, 1, "/f"), 0,
             "a read after a write flushes the fork that wrote on an Apple "
             "server");
    TEST_int(utest_a_window_follows_the_flush(1, 0), 0,
             "a file read whole by a reader opened after a write is asked "
             "for behind the flush");
    TEST_int(utest_a_window_follows_the_flush(0, 1), 0,
             "a read of 64 KiB after a write is asked for behind the flush");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY | O_SYNC, 0, "/F"), 0,
             "a write through another spelling of the file's name ends its "
             "windows");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY, 0, "/F"), 0,
             "a write behind through another spelling is read by the reader");
    TEST_int(utest_an_exchange_ends_the_windows(0), 0,
             "an exchange of two files ends the windows of both");
    TEST_int(utest_an_exchange_ends_the_windows(1), 0,
             "a rename onto a file's name, sent as an exchange, ends the "
             "windows of both files");
    TEST_int(utest_an_exchange_ends_the_windows(2), 0,
             "a rename whose exchange goes unanswered ends the windows of "
             "both files");
    return test_tap_finish();
}
