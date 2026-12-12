/*
 * test_write_behind.c: the writes of an open fork on a volume with a window
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of an open fork's writes on a volume with a window,
 *        against the fake AFP server
 */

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
#include <utime.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/behind.h"
#include "lib/client.h"
#include "lib/did.h"
#include "lib/dsi.h"
#include "lib/forklist.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "lib/resource.h"
#include "tap.h"

/* A window of quanta fits the smallest socket buffer behind a held answer */
#define QUANTUM 512

/* The least length the client has the server copy */
#define COPIED (1024U * 1024U)

/* The pause between a wait's looks; the waits count it as 5 ms */
static const struct timespec step = { 0, 5 * 1000 * 1000 };

/* The log lines of a write to "f" the server did not acknowledge */
static int failed_writes_logged;

/*!
 * @brief Drop a log line, counting those of an unacknowledged write to "f"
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

    if (strstr(message, "File 'f': write not acknowledged: ") != NULL) {
        __atomic_add_fetch(&failed_writes_logged, 1, __ATOMIC_RELEASE);
    }
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = discard_log,
};

/*!
 * @brief Start a fake server whose volume has a window and sends no locks
 *
 * @param[in,out] fake    the fake server, zeroed and with its knobs set
 * @param[in]     window  the requests its reads and its writes keep out
 * @returns 0, or -1
 */
static int start(struct afp_fake_server *fake, unsigned int window)
{
    fake->file_params = 1;
    fake->params_cnid = 7;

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
 * @brief End a case: close its fork, free its handle, stop the fake server
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] fp      the case's handle, or NULL without one
 * @param[in]     want    what the close is to return
 * @param[in]     number  the close's step number
 * @param[in]     ret     0, or the number of the step that failed before
 * @returns ret, or number where the close is the first step to fail
 */
static int finish(struct afp_fake_server *fake, struct afp_file_info *fp,
                  int want, int number, int ret)
{
    if (fp != NULL && ml_close(&fake->volume, fp) != want && ret == 0) {
        ret = number;
    }

    free(fp);
    afp_fake_server_stop(fake);
    return ret;
}

/*!
 * @brief Wait until the server's file has a length
 *
 * @param[in] fake  the fake server
 * @param[in] want  the length
 * @param[in] ms    how long to wait at most
 * @returns 1 once the length is want, 0 when it is not after ms
 */
static int length_becomes(const struct afp_fake_server *fake, size_t want,
                          int ms)
{
    for (int waited = 0; waited <= ms; waited += 5) {
        if (__atomic_load_n(&fake->data_length, __ATOMIC_RELAXED) == want) {
            return 1;
        }

        nanosleep(&step, NULL);
    }

    return 0;
}

/*!
 * @brief Count the requests of a command the client has written
 *
 * It moves in the call that sends the request; the server's, at its arrival.
 *
 * @param[in,out] fake     the fake server
 * @param[in]     command  the AFP command
 * @returns the count
 */
static uint64_t written_out(struct afp_fake_server *fake, uint8_t command)
{
    uint64_t count;
    pthread_mutex_lock(&fake->server->send_mutex);
    count = fake->server->stats.commands[command];
    pthread_mutex_unlock(&fake->server->send_mutex);
    return count;
}

/*!
 * @brief Wait until the client has written a count of requests of a command
 *
 * A request is queued a moment before its sender writes it.
 *
 * @param[in,out] fake     the fake server
 * @param[in]     command  the AFP command
 * @param[in]     want     the count
 * @returns 1 once the count is want, 0 when it is not after five seconds
 */
static int written_becomes(struct afp_fake_server *fake, uint8_t command,
                           uint64_t want)
{
    const struct timespec step = { 0, 5 * 1000 * 1000 };

    for (int waited = 0; waited <= 5000; waited += 5) {
        if (written_out(fake, command) == want) {
            return 1;
        }

        nanosleep(&step, NULL);
    }

    return 0;
}

/*!
 * @brief Write bytes that a reconnect keeps from leaving: the fork holds them
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] fp      the open fork
 * @param[in]     data    the bytes
 * @param[in]     size    how many, short of a quantum
 * @param[in]     offset  where they go
 * @returns what the write returned, or -1 while a reconnect is on its way
 */
static int write_held(struct afp_fake_server *fake, struct afp_file_info *fp,
                      const char *data, size_t size, off_t offset)
{
    int ret;

    if (!afp_server_reconnect_try_begin(fake->server)) {
        return -1;
    }

    ret = ml_write(&fake->volume, data, size, offset, 0, fp);
    afp_server_reconnect_end(fake->server);
    return ret;
}

/* What the cases' files receive, and the bytes the cases write */
static unsigned char received[4 * QUANTUM];
static char pattern[4 * QUANTUM];

/*!
 * @brief Have the server keep the bytes it is written, and fill the pattern
 *
 * @param[in,out] fake  the fake server, started
 */
static void keep_written(struct afp_fake_server *fake)
{
    memset(received, 0, sizeof(received));

    for (size_t i = 0; i < sizeof(pattern); i++) {
        pattern[i] = (char)(i * 13 + i / 251 + 1);
    }

    fake->written = received;
    fake->written_room = sizeof(received);
}

/*!
 * @brief Read the fork number a fork's request carries
 *
 * @param[in] fake  the fake server
 * @param[in] i     the request's place among those received, or -1
 * @returns the fork number, or 0, which no fork has, without a request
 */
static unsigned int fork_of(const struct afp_fake_server *fake, int i)
{
    if (i < 0) {
        return 0;
    }

    return (unsigned int) fake->requests[i][2] << 8 | fake->requests[i][3];
}

/* A write made on a thread of its own */
struct write_call {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;
    off_t offsets[4];   /*!< where each write of a quantum goes */
    int count;          /*!< how many of them */
    int at;             /*!< the write it has come to, from 1; atomic */
    int result;         /*!< 0, or what the first write that failed returned */
    int done;           /*!< whether the writes returned; read atomically */
};

/*!
 * @brief Write a call's quanta in turn
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *write_quanta(void *arg)
{
    struct write_call *c = arg;

    for (int i = 0; i < c->count && c->result == 0; i++) {
        int ret;
        __atomic_store_n(&c->at, i + 1, __ATOMIC_RELEASE);
        ret = ml_write(&c->fake->volume, pattern + c->offsets[i], QUANTUM,
                       c->offsets[i], 0, c->fp);

        if (ret != QUANTUM) {
            c->result = ret ? ret : -1;
        }
    }

    __atomic_store_n(&c->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Bytes behind a write on its way leave as one request of a quantum
 *
 * The 100 bytes past it wait for both replies, and leave with no further call.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_small_writes_join_into_a_quantum(void)
{
    const size_t piece = QUANTUM / 16;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int second;
    int third;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    keep_written(&fake);

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, pattern, piece, 0, 0, fp) != (int) piece
               || afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    for (size_t i = 1; ret == 0 && i <= 16; i++) {
        if (ml_write(&fake.volume, pattern + i * piece, piece,
                     (off_t)(i * piece), 0, fp) != (int) piece
                || written_out(&fake, afpWriteExt) != (i < 16 ? 1U : 2U)) {
            ret = 4;
        }
    }

    if (ret == 0 && (ml_write(&fake.volume, pattern + 17 * piece, 100,
                              (off_t)(17 * piece), 0, fp) != 100
                     || written_out(&fake, afpWriteExt) != 2)) {
        ret = 5;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (!afp_fake_server_count_becomes(&fake, afpWriteExt, 3)
                     || !length_becomes(&fake, 17 * piece + 100, 2000))) {
        ret = 6;
    }

    second = afp_fake_server_request_of(&fake, afpWriteExt, 1);
    third = afp_fake_server_request_of(&fake, afpWriteExt, 2);

    if (ret == 0 && (afp_fake_server_value_of(&fake, second, 4) != piece
                     || afp_fake_server_value_of(&fake, second, 12) != QUANTUM
                     || afp_fake_server_value_of(&fake, third, 12) != 100)) {
        ret = 6;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);

    /* The server's thread has ended: what it kept is the test's to read. */
    if (ret == 0 && memcmp(received, pattern, 17 * piece + 100) != 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A fork with no write on its way sends bytes short of a quantum at once
 *
 * Their reply, taken with no call, ends the least length they gave the file.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_bytes_leave_at_once_with_none_on_their_way(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_listing l;
    char path[112];
    uint64_t shown = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 200;
    fake.listing_lengths = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    afp_fake_server_list_dir(&fake, path, sizeof(path));

    if (ml_open(&fake.volume, path, O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data)
               || written_out(&fake, afpWriteExt) != 1) {
        ret = 3;
    } else if (!length_becomes(&fake, sizeof(data), 2000)
               || !afp_fake_server_queued_becomes(&fake, 0)) {
        ret = 4;
    } else {
        /* Another client cuts the file once the server has the write: a
         * listing numbered after the landing's note shows it cut. */
        __atomic_store_n(&fake.data_length, 10, __ATOMIC_RELAXED);

        for (int tries = 0; ret == 0 && shown != 10 && tries < 400; tries++) {
            if (ml_list_directory(&fake.volume, "/dir", &l) != 0
                    || l.count != 1) {
                ret = 5;
            } else {
                shown = l.entries[0].size;
            }

            afp_listing_free(&l);
            nanosleep(&step, NULL);
        }

        if (ret == 0 && shown != 10) {
            ret = 5;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 6;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief No fork's bytes wait for another fork's reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_held_bytes_wait_for_no_other_reply(void)
{
    static const char data[10];
    static const char *const paths[] = { "/a", "/b", "/c" };
    struct afp_fake_server fake;
    struct afp_file_info *fp[3] = { NULL, NULL, NULL };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The server answers the opens before it holds a write's answer. */
    for (int i = 0; ret == 0 && i < 3; i++) {
        if (ml_open(&fake.volume, paths[i], O_WRONLY, &fp[i]) != 0) {
            ret = 2;
        }
    }

    for (int i = 0; ret == 0 && i < 3; i++) {
        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp[i])
                != (int) sizeof(data)
                || written_out(&fake, afpWriteExt) != (uint64_t) i + 1) {
            ret = 3;
        }
    }

    if (ret == 0 && (afp_fake_server_wait_held(&fake) != 0
                     || !afp_fake_server_queued_becomes(&fake, 3))) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    for (int i = 0; i < 3; i++) {
        if (fp[i] != NULL && ml_close(&fake.volume, fp[i]) != 0 && ret == 0) {
            ret = 5;
        }

        free(fp[i]);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write past the window or over bytes on their way waits for a reply
 *
 * @param[in] overlap  whether the third write is over the first's bytes
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_without_room_waits(int overlap)
{
    const struct timespec settle = { 0, 100 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct write_call call;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.hold = afpWriteExt;

    if (start(&fake, overlap ? 4 : 2) != 0) {
        return 1;
    }

    call.fake = &fake;

    if (overlap) {
        call.count = 3;
        call.offsets[0] = 0;
        call.offsets[1] = 2 * QUANTUM;
        call.offsets[2] = 0;
    } else {
        keep_written(&fake);
        call.count = 4;

        for (int i = 0; i < call.count; i++) {
            call.offsets[i] = (off_t) i * QUANTUM;
        }
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &call.fp) != 0) {
        ret = 2;
    } else if (pthread_create(&thread, NULL, write_quanta, &call) != 0) {
        ret = 3;
    } else {
        if (afp_fake_server_wait_held(&fake) != 0
                || !afp_fake_server_queued_becomes(&fake, 2)) {
            ret = 4;
        } else {
            for (int i = 0; i < 400
                    && __atomic_load_n(&call.at, __ATOMIC_ACQUIRE) < 3; i++) {
                nanosleep(&step, NULL);
            }

            nanosleep(&settle, NULL);

            /* A writer short of its third write would show nothing. */
            if (__atomic_load_n(&call.at, __ATOMIC_ACQUIRE) < 3
                    || afp_fake_server_queued(&fake) != 2) {
                ret = 5;
            }
        }

        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && call.result != 0) {
            ret = 6;
        }
    }

    if (call.fp != NULL && ml_close(&fake.volume, call.fp) != 0 && ret == 0) {
        ret = 7;
    }

    if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt)
                     != (overlap ? 3U : 4U)
                     || (!overlap
                         && !length_becomes(&fake, 4 * QUANTUM, 0)))) {
        ret = 8;
    }

    free(call.fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && !overlap
            && memcmp(received, pattern, sizeof(received)) != 0) {
        ret = 9;
    }

    return ret;
}

/* The quanta utest_the_most_writes_are_kept_on_their_way() writes at once */
#define MOST_QUANTA (AFP_WRITEBEHIND_MAX + 6)

/* A write of many quanta made on a thread of its own */
struct long_write {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;
    const char *data;
    size_t size;
    int result;
};

/*!
 * @brief Write a long write's bytes in one call, from the file's start
 *
 * @param[in,out] arg  the write
 * @returns NULL
 */
static void *write_long(void *arg)
{
    struct long_write *w = arg;
    w->result = ml_write(&w->fake->volume, w->data, w->size, 0, 0, w->fp);
    return NULL;
}

/*!
 * @brief A volume set to the most writes keeps that many on their way
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_most_writes_are_kept_on_their_way(void)
{
    static unsigned char got[MOST_QUANTA * QUANTUM];
    static char bytes[MOST_QUANTA * QUANTUM];
    const struct timespec settle = { 0, 100 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct long_write w;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&w, 0, sizeof(w));
    memset(got, 0, sizeof(got));
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;

    for (size_t i = 0; i < sizeof(bytes); i++) {
        bytes[i] = (char)(i * 13 + i / 251 + 1);
    }

    if (start(&fake, AFP_WRITEBEHIND_MAX) != 0) {
        return 1;
    }

    fake.written = got;
    fake.written_room = sizeof(got);
    w.fake = &fake;
    w.data = bytes;
    w.size = sizeof(bytes);

    if (ml_open(&fake.volume, "/f", O_WRONLY, &w.fp) != 0) {
        ret = 2;
    } else if (pthread_create(&thread, NULL, write_long, &w) != 0) {
        ret = 3;
    } else {
        if (afp_fake_server_wait_held(&fake) != 0
                || !afp_fake_server_queued_becomes(&fake,
                                                   AFP_WRITEBEHIND_MAX)) {
            ret = 4;
        } else {
            nanosleep(&settle, NULL);

            /* One more on its way would show by now. */
            if (afp_fake_server_queued(&fake) != AFP_WRITEBEHIND_MAX) {
                ret = 5;
            }
        }

        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && w.result != (int) sizeof(bytes)) {
            ret = 6;
        }
    }

    if (w.fp != NULL && ml_close(&fake.volume, w.fp) != 0 && ret == 0) {
        ret = 7;
    }

    if (ret == 0 && !length_becomes(&fake, sizeof(bytes), 0)) {
        ret = 8;
    }

    free(w.fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && memcmp(got, bytes, sizeof(got)) != 0) {
        ret = 9;
    }

    return ret;
}

/*!
 * @brief A volume's reads ahead and writes behind start by their own counts
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_each_count_starts_its_own(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.volume.writebehind = 0;

    if (ml_open(&fake.volume, "/f", O_RDWR, &fp) != 0) {
        ret = 2;
    } else if (fp->ahead == NULL || fp->behind != NULL) {
        ret = 3;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    free(fp);
    fp = NULL;
    fake.volume.writebehind = 4;
    fake.volume.readahead = 0;

    if (ret == 0 && ml_open(&fake.volume, "/f", O_RDWR, &fp) != 0) {
        ret = 5;
    } else if (ret == 0 && (fp->ahead != NULL || fp->behind == NULL)) {
        ret = 6;
    }

    return finish(&fake, fp, 0, 7, ret);
}

/*!
 * @brief A fork whose writes go unanswered fails its flush after one wait
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unanswered_writes_fail_after_one_wait(void)
{
    static const char data[QUANTUM];
    const struct timespec past_the_wait = { 4, 200 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct timespec before;
    struct timespec after;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;

    if (start(&fake, 8) != 0) {
        return 1;
    }

    fake.server->dsi_default_timeout = 4;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    }

    for (int i = 0; ret == 0 && i < 8; i++) {
        if (i == 7) {
            nanosleep(&past_the_wait, NULL);
        }

        if (ml_write(&fake.volume, data, sizeof(data), (off_t) i * QUANTUM, 0,
                     fp) != QUANTUM) {
            ret = 3;
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &before);

    if (ret == 0 && ml_fsync(&fake.volume, fp) != -EIO) {
        ret = 4;
    }

    clock_gettime(CLOCK_MONOTONIC, &after);

    /* Waited for, the eighth write would keep the flush four seconds. */
    if (ret == 0 && (after.tv_sec - before.tv_sec) * 1000
            + (after.tv_nsec - before.tv_nsec) / 1000000 >= 2000) {
        ret = 5;
    }

    afp_fake_server_release(&fake);

    /* The close returns the fork's failure. */
    if (fp != NULL) {
        ml_close(&fake.volume, fp);
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A stat behind unanswered writes fails with them, its request unsent
 *
 * A stat after the writes' wait and a suspend send theirs.
 *
 * @param[in] how  0 a stat, 1 a stat after the writes' wait, 2 a change of the
 *                 file's time, 3 a suspend, 4 and 5 a stat behind held bytes
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_behind_unanswered_writes_fails_with_them(int how)
{
    static const char data[QUANTUM];
    const struct timespec past_the_wait = { 1, 200 * 1000 * 1000 };
    const int late = how == 1;
    const int quanta = how == 5 ? 0 : how == 4 ? 1 : 2;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct utimbuf times = { 1000000000, 1000000000 };
    struct stat st;
    unsigned int looks = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;

    if (start(&fake, how == 4 ? 1 : 8) != 0) {
        return 1;
    }

    /* A slow machine comes to the stat within three seconds. */
    fake.server->dsi_default_timeout = late ? 1 : 3;
    /* The suspend finds the volume among its server's. */
    fake.volume.attached = AFP_VOLUME_ATTACHED;
    fake.server->volumes = &fake.volume;
    fake.server->num_volumes = 1;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    }

    for (int i = 0; ret == 0 && i < quanta; i++) {
        if (ml_write(&fake.volume, data, sizeof(data), (off_t) i * QUANTUM, 0,
                     fp) != QUANTUM) {
            ret = 3;
        }
    }

    /* Held bytes: behind the quantum on its way, or kept by a reconnect. */
    if (ret == 0 && how == 4
            && ml_write(&fake.volume, data, 100, QUANTUM, 0, fp) != 100) {
        ret = 3;
    } else if (ret == 0 && how == 5
               && write_held(&fake, fp, data, 100, 0) != 100) {
        ret = 3;
    }

    if (ret == 0 && quanta > 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    }

    /* The server reads no request behind the write it holds. */
    looks = afp_fake_server_count(&fake, afpGetFileDirParms);

    if (late) {
        nanosleep(&past_the_wait, NULL);
    }

    if (ret == 0 && how == 2
            && ml_utime(&fake.volume, "/f", &times) != -EIO) {
        ret = 5;
    } else if (ret == 0 && how == 3
               && afp_server_suspend(fake.server) != -1) {
        ret = 5;
    } else if (ret == 0 && how != 2 && how != 3
               && ml_getattr_fresh(&fake.volume, "/f", &st) != -EIO) {
        ret = 5;
    }

    /* The next stat's answer comes after every request written before it,
     * and a slow machine brings each within three seconds of the last. */
    fake.server->dsi_default_timeout = 3;
    afp_fake_server_release(&fake);

    if (ret == 0 && ml_getattr_fresh(&fake.volume, "/f", &st) != 0) {
        ret = 6;
    }

    /* The first call sent no FPGetFileDirParms, but for the late stat. */
    if (ret == 0 && afp_fake_server_count(&fake, afpGetFileDirParms)
            != looks + 1 + (unsigned int) late) {
        ret = 7;
    } else if (ret == 0
               && afp_fake_server_count(&fake, afpSetFileDirParms) != 0) {
        ret = 8;
    } else if (ret == 0 && afp_fake_server_count(&fake, afpZzzzz)
               != (unsigned int)(how == 3)) {
        ret = 9;
    }

    /* The close returns the fork's failure. */
    if (fp != NULL) {
        ml_close(&fake.volume, fp);
    }

    free(fp);
    fake.server->volumes = NULL;
    fake.server->num_volumes = 0;
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A stat behind a waiting writer's fork lock fails with the writer
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_that_waits_for_a_writer_fails_with_it(void)
{
    /* Time for the writer to take the fork's lock in its third write. */
    const struct timespec settle = { 0, 200 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct write_call call;
    struct stat st;
    pthread_t writer;
    unsigned int looks = 0;
    int started = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.hold = afpWriteExt;

    if (start(&fake, 2) != 0) {
        return 1;
    }

    /* A slow machine comes to the stat within three seconds. */
    fake.server->dsi_default_timeout = 3;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    }

    call.fake = &fake;
    call.fp = fp;
    call.count = 3;

    for (int i = 0; i < call.count; i++) {
        call.offsets[i] = (off_t) i * QUANTUM;
    }

    if (ret == 0 && pthread_create(&writer, NULL, write_quanta, &call) != 0) {
        ret = 3;
    }

    started = ret == 0;

    if (ret == 0 && (afp_fake_server_wait_held(&fake) != 0
                     || !afp_fake_server_queued_becomes(&fake, 2))) {
        ret = 4;
    }

    for (int i = 0; ret == 0 && i < 400
            && __atomic_load_n(&call.at, __ATOMIC_ACQUIRE) < 3; i++) {
        nanosleep(&step, NULL);
    }

    nanosleep(&settle, NULL);
    /* The server reads no request behind the write it holds. */
    looks = afp_fake_server_count(&fake, afpGetFileDirParms);

    if (ret == 0 && ml_getattr_fresh(&fake.volume, "/f", &st) != -EIO) {
        ret = 5;
    }

    /* The writer's wait has run out by now, or does within its time. */
    if (started) {
        pthread_join(writer, NULL);
    }

    if (ret == 0 && call.result >= 0) {
        ret = 6;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && ml_getattr_fresh(&fake.volume, "/f", &st) != 0) {
        ret = 7;
    }

    /* The first stat asked the server nothing. */
    if (ret == 0
            && afp_fake_server_count(&fake, afpGetFileDirParms) != looks + 1) {
        ret = 8;
    }

    /* The close returns the fork's failure. */
    if (fp != NULL) {
        ml_close(&fake.volume, fp);
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/* A stat made on a thread of its own */
struct stat_call {
    struct afp_fake_server *fake;
    int result;     /*!< what the stat returned */
};

/*!
 * @brief Make a call's stat of the cases' file, asking the server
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
 * @brief A reply beside a wait that ran out fails no call begun after it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_renewed_deadline_fails_no_later_call(void)
{
    static const char data[QUANTUM];
    const struct timespec in_the_wait = { 1, 0 };
    /* A second and a half for the stat's thread to come to the lock. */
    const struct timespec past_the_wait = { 3, 500 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct dsi_request *oldest;
    struct stat_call call;
    struct stat st;
    pthread_t thread;
    int started = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.hold = afpWriteExt;

    if (start(&fake, 8) != 0) {
        return 1;
    }

    fake.server->dsi_default_timeout = 3;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != QUANTUM) {
        ret = 3;
    } else if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    }

    call.fake = &fake;

    if (ret == 0 && pthread_create(&thread, NULL, stat_fresh, &call) != 0) {
        ret = 5;
    }

    started = ret == 0;

    if (started) {
        nanosleep(&in_the_wait, NULL);
        pthread_mutex_lock(&fake.server->request_queue_mutex);
        nanosleep(&past_the_wait, NULL);
        oldest = fake.server->command_requests;

        /* As restart_waits() does at a reply. */
        if (oldest != NULL) {
            pthread_mutex_lock(&oldest->waiting_mutex);
            oldest->deadline.tv_sec += 10;
            pthread_mutex_unlock(&oldest->waiting_mutex);
        }

        pthread_mutex_unlock(&fake.server->request_queue_mutex);
        pthread_join(thread, NULL);
    }

    if (ret == 0 && call.result != -EIO) {
        ret = 6;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && ml_getattr_fresh(&fake.volume, "/f", &st) != 0) {
        ret = 7;
    }

    /* The close returns the fork's failure. */
    if (fp != NULL) {
        ml_close(&fake.volume, fp);
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A refused write fails its fork's flush, writes and close, logged once
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_failure_stays_with_the_fork(void)
{
    static const char data[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int logged = __atomic_load_n(&failed_writes_logged, __ATOMIC_ACQUIRE);
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;

    if (start(&fake, 1) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data)) {
        ret = 3;
    } else if (ml_fsync(&fake.volume, fp) != -ENOSPC) {
        ret = 4;
    } else if (ml_write(&fake.volume, data, 100, QUANTUM, 0, fp) != -ENOSPC
               || afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 5;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != -ENOSPC && ret == 0) {
        ret = 6;
    }

    if (ret == 0 && __atomic_load_n(&failed_writes_logged, __ATOMIC_ACQUIRE)
            != logged + 1) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Writes through two forks of a file reach the server in their order
 *
 * @param[in] append  1 for the second fork's write to be an append
 * @param[in] name    the second fork's path: the first's, or another spelling
 * @returns 0, or the number of the step that failed
 */
static int utest_two_forks_write_in_order(int append, const char *name)
{
    static const char data[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *a = NULL;
    struct afp_file_info *b = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &a) != 0) {
        ret = 2;
    } else if (write_held(&fake, a, data, 100, 0) != 100
               || written_out(&fake, afpWriteExt) != 0) {
        ret = 3;
    } else if (ml_open(&fake.volume, name, O_WRONLY, &b) != 0) {
        ret = 4;
    } else if (ml_write(&fake.volume, data, 100, 0, append, b) != 100) {
        ret = 5;
    } else if (afp_fake_server_count(&fake, afpWriteExt) != 2
               || fork_of(&fake,
                          afp_fake_server_request_of(&fake, afpWriteExt, 0))
               != AFP_FAKE_SERVER_FORK
               || fork_of(&fake,
                          afp_fake_server_request_of(&fake, afpWriteExt, 1))
               != AFP_FAKE_SERVER_FORK + 1
               || (append && !length_becomes(&fake, 200, 0))) {
        ret = 6;
    }

    if (b != NULL && ml_close(&fake.volume, b) != 0 && ret == 0) {
        ret = 7;
    }

    if (a != NULL && ml_close(&fake.volume, a) != 0 && ret == 0) {
        ret = 8;
    }

    free(a);
    free(b);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The server refuses a closed fork's number beside an open fork
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_closed_fork_is_refused_beside_an_open_one(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *a = NULL;
    struct afp_file_info *b = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/a", O_WRONLY, &a) != 0
            || ml_open(&fake.volume, "/b", O_WRONLY, &b) != 0) {
        ret = 2;
    }

    if (b != NULL && ml_close(&fake.volume, b) != 0 && ret == 0) {
        ret = 3;
    }

    if (ret == 0 && afp_flushfork(&fake.volume, AFP_FAKE_SERVER_FORK + 1,
                                  DSI_DEFAULT_TIMEOUT) != kFPParamErr) {
        ret = 4;
    } else if (ret == 0 && afp_flushfork(&fake.volume, AFP_FAKE_SERVER_FORK,
                                         DSI_DEFAULT_TIMEOUT) != kFPNoErr) {
        ret = 5;
    }

    if (a != NULL && ml_close(&fake.volume, a) != 0 && ret == 0) {
        ret = 6;
    }

    free(a);
    free(b);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Held bytes land before a request that reads or changes their file
 *
 * @param[in] what  the request's AFP command; afpSetFileParms stands for the
 *                  Finder information's FPSetFileDirParms
 * @returns 0, or the number of the step that failed
 */
static int utest_held_bytes_land_first(uint8_t what)
{
    static const char data[100];
    char buf[32];
    struct afp_fake_server fake;
    struct afp_file_info *a = NULL;
    struct afp_file_info *b = NULL;
    struct utimbuf times = { 1700000000, 1700000000 };
    struct stat st;
    unsigned int looks;
    int eof = 0;
    int ret = 0;
    int wrote;
    int then;
    int looked;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;
    fake.read_file = 1;
    fake.data_length = 4096;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &a) != 0) {
        ret = 2;
    } else if (write_held(&fake, a, data, sizeof(data), 0)
               != (int) sizeof(data)
               || written_out(&fake, afpWriteExt) != 0) {
        ret = 3;
    }

    if (ret == 0 && what == afpReadExt
            && (ml_open(&fake.volume, "/f", O_RDONLY, &b) != 0
                || ml_read(&fake.volume, buf, sizeof(buf), 0, b, &eof)
                != (int) sizeof(buf))) {
        ret = 4;
    } else if (ret == 0 && what == afpSetForkParms
               && ml_open(&fake.volume, "/f", O_WRONLY | O_TRUNC, &b) != 0) {
        ret = 4;
    } else if (ret == 0 && what == afpSetFileDirParms
               && ml_utime(&fake.volume, "/f", &times) != 0) {
        ret = 4;
    } else if (ret == 0 && what == afpSetFileParms
               && (ml_open(&fake.volume, "/.AppleDouble/f.finderinfo",
                           O_WRONLY, &b) != 0
                   || ml_write(&fake.volume, data, 32, 0, 0, b) != 32)) {
        ret = 4;
    } else if (ret == 0 && what == afpGetFileDirParms
               && ml_getattr_fresh(&fake.volume, "/f", &st) != 0) {
        ret = 4;
    } else if (ret == 0 && what == afpMoveAndRename) {
        /* The new name is free: the server knows no object at it. */
        fake.refuse = afpGetFileDirParms;
        fake.refusal = kFPObjectNotFound;
        (void) ml_rename(&fake.volume, "/f", "/g");
        fake.refuse = 0;
    } else if (ret == 0 && what == afpExchangeFiles) {
        (void) ml_exchange(&fake.volume, "/f", "/g");
    }

    wrote = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    /* A stat's request is the last of its command, after the open's. */
    then = afp_fake_server_request_of(&fake, what == afpSetFileParms
                                      ? afpSetFileDirParms : what,
                                      what == afpGetFileDirParms
                                      ? afp_fake_server_count(&fake, what) - 1
                                      : 0);

    if (ret == 0 && (wrote < 0 || then < 0 || wrote > then)) {
        ret = 5;
    }

    looks = afp_fake_server_count(&fake, afpGetFileDirParms);
    looked = afp_fake_server_request_of(&fake, afpGetFileDirParms, looks - 1);

    /* The set carries the date its read found: that read, its command's
     * last, lies between the write, whose date it would undo, and the set. */
    if (ret == 0 && what == afpSetFileParms
            && (looked < wrote || looked > then)) {
        ret = 8;
    }

    if (b != NULL && ml_close(&fake.volume, b) != 0 && ret == 0) {
        ret = 6;
    }

    if (a != NULL && ml_close(&fake.volume, a) != 0 && ret == 0) {
        ret = 7;
    }

    free(a);
    free(b);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A Finder information write under another spelling follows held bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_finder_information_follows_a_fork_of_another_spelling(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    unsigned int looks;
    int looked;
    int wrote;
    int then;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.cnid_by_name = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The kernel's lookup of the set's path gives the cache its node ID. */
    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0
            || ml_getattr(&fake.volume, "/F", &st) != 0) {
        ret = 2;
    } else if (write_held(&fake, fp, data, sizeof(data), 0)
               != (int) sizeof(data)
               || written_out(&fake, afpWriteExt) != 0) {
        ret = 3;
    } else if (ml_setfinderinfo(&fake.volume, "/F", data, 32) != 0) {
        ret = 4;
    }

    wrote = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    then = afp_fake_server_request_of(&fake, afpSetFileDirParms, 0);
    looks = afp_fake_server_count(&fake, afpGetFileDirParms);
    looked = afp_fake_server_request_of(&fake, afpGetFileDirParms, looks - 1);

    /* The set carries the date its read found: that read, its command's
     * last, lies between the write and the set. */
    if (ret == 0 && (wrote < 0 || looked < wrote || looked > then)) {
        ret = 5;
    }

    return finish(&fake, fp, 0, 6, ret);
}

/*!
 * @brief A Finder information handle written once its name left the cache
 *        follows the bytes a fork of another spelling holds
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_finder_information_handle_follows_another_spelling(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_file_info info;
    size_t written = 0;
    unsigned int looks;
    int opened = 0;
    int looked;
    int wrote;
    int then;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&info, 0, sizeof(info));
    fake.cnid_by_name = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0
            || appledouble_open_meta(&fake.volume, "/F", AFP_META_FINDERINFO,
                                     O_RDWR, &info) < 0) {
        ret = 2;
    } else {
        opened = 1;

        if (write_held(&fake, fp, data, sizeof(data), 0)
                != (int) sizeof(data)
                || written_out(&fake, afpWriteExt) != 0) {
            ret = 3;
        } else {
            /* The handle outlives its name's entry, as after the cache's
             * time. */
            dir_cache_remove(&fake.volume, info.did, info.name);

            if (appledouble_write(&fake.volume, &info, data, 32, 0, &written)
                    != 1 || written != 32) {
                ret = 4;
            }
        }
    }

    wrote = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    then = afp_fake_server_request_of(&fake, afpSetFileDirParms, 0);
    looks = afp_fake_server_count(&fake, afpGetFileDirParms);
    looked = afp_fake_server_request_of(&fake, afpGetFileDirParms, looks - 1);

    /* The set's date comes from a read between the write and the set. */
    if (ret == 0 && (wrote < 0 || looked < wrote || looked > then)) {
        ret = 5;
    }

    if (opened) {
        appledouble_close(&fake.volume, &info);
    }

    return finish(&fake, fp, 0, 6, ret);
}

/*!
 * @brief An unmount sends what each fork holds before it closes the fork
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unmount_sends_before_it_closes(void)
{
    static const char data[10];
    static const char *const paths[] = { "/a", "/b", "/c" };
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    for (int i = 0; ret == 0 && i < 3; i++) {
        if (ml_open(&fake.volume, paths[i], O_WRONLY, &fp) != 0
                || write_held(&fake, fp, data, sizeof(data), 0)
                != (int) sizeof(data)) {
            ret = 2;
        }
    }

    if (ret == 0 && written_out(&fake, afpWriteExt) != 0) {
        ret = 3;
    }

    /* The list's records are the unmount's to free. */
    remove_fork_list(&fake.volume);

    for (unsigned int i = 0; ret == 0 && i < 3; i++) {
        int wrote = afp_fake_server_request_of(&fake, afpWriteExt, i);
        int closed = -1;

        for (unsigned int k = 0; wrote >= 0 && k < 3; k++) {
            int c = afp_fake_server_request_of(&fake, afpCloseFork, k);

            if (c >= 0 && fork_of(&fake, c) == fork_of(&fake, wrote)) {
                closed = c;
            }
        }

        if (wrote < 0 || closed < wrote) {
            ret = 4;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A copy on the server follows the bytes its source's fork holds
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_server_copy_follows_held_bytes(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *writer = NULL;
    struct afp_file_info *in = NULL;
    struct afp_file_info *out = NULL;
    int wrote;
    int copied;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;
    fake.data_length = COPIED;
    /* The target is another file: its drain sends nothing of the source's. */
    fake.cnid_by_name = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.server->flags = kSupportsCopyfile;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &writer) != 0
            || ml_open(&fake.volume, "/f", O_RDONLY, &in) != 0
            || ml_open(&fake.volume, "/g", O_WRONLY | O_CREAT, &out) != 0) {
        ret = 2;
    } else if (write_held(&fake, writer, data, sizeof(data), 0)
               != (int) sizeof(data)
               || written_out(&fake, afpWriteExt) != 0) {
        ret = 3;
    } else {
        /* The copy reads the source's parameters, then the target's, which
         * a new file has empty; the fake gives every open one length. */
        fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));
        out->size = 0;
        (void) ml_copy_range_within(&fake.volume, in, 0, out, 0, COPIED,
                                    SIZE_MAX);
    }

    wrote = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    copied = afp_fake_server_request_of(&fake, afpCopyFile, 0);

    if (ret == 0 && (wrote < 0 || copied < wrote)) {
        ret = 4;
    }

    if (out != NULL) {
        ml_close(&fake.volume, out);
    }

    if (in != NULL) {
        ml_close(&fake.volume, in);
    }

    if (writer != NULL && ml_close(&fake.volume, writer) != 0 && ret == 0) {
        ret = 5;
    }

    free(out);
    free(in);
    free(writer);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A handle a new session left without its fork fails a write at once
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_handle_without_a_fork_fails_at_once(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        forget_open_forks(&fake.volume);

        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp) != -EIO) {
            ret = 3;
        }
    }

    return finish(&fake, fp, 0, 4, ret);
}

/*!
 * @brief A write on a session that sleeps fails, and the fork stays usable
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_on_a_sleeping_session_fails(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        fake.server->connect_state = SERVER_STATE_DISCONNECTED;
        afp_server_set_suspended(fake.server, 1);

        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp) != -EIO) {
            ret = 3;
        }

        fake.server->connect_state = SERVER_STATE_CONNECTED;
        afp_server_set_suspended(fake.server, 0);

        if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                         != (int) sizeof(data)
                         || ml_fsync(&fake.volume, fp) != 0)) {
            ret = 4;
        }
    }

    return finish(&fake, fp, 0, 5, ret);
}

/*!
 * @brief Bytes held through a reconnect leave once it ends, with no call
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_held_bytes_outlast_a_reconnect(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (write_held(&fake, fp, data, sizeof(data), 0)
               != (int) sizeof(data)
               || written_out(&fake, afpWriteExt) != 0) {
        ret = 3;
    } else {
        /* As a reconnect's end does. */
        write_behind_wake(fake.server);

        if (!afp_fake_server_count_becomes(&fake, afpWriteExt, 1)) {
            ret = 5;
        } else if (ml_write(&fake.volume, data, sizeof(data), sizeof(data),
                            0, fp) != (int) sizeof(data)
                   || ml_fsync(&fake.volume, fp) != 0) {
            ret = 6;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    if (ret == 0 && !length_becomes(&fake, 2 * sizeof(data), 0)) {
        ret = 8;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Count the forks of the session whose close never left
 *
 * @param[in,out] fake  the fake server
 * @returns the count
 */
static unsigned int closes_kept(struct afp_fake_server *fake)
{
    unsigned int kept;
    pthread_mutex_lock(&fake->server->unclosed_forks_mutex);
    kept = fake->server->num_unclosed_forks;
    pthread_mutex_unlock(&fake->server->unclosed_forks_mutex);
    return kept;
}

/*!
 * @brief A close kept beside a reconnect that changed nothing leaves at a reply
 *
 * The reconnect's end sends no close: the next request after a reply does.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_kept_beside_a_reconnect_leaves_at_a_reply(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct utimbuf times = { 1700000000, 1700000000 };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0
            || !afp_server_reconnect_try_begin(fake.server)) {
        ret = 2;
    } else {
        /* The close fails: its request cannot leave. */
        (void) ml_close(&fake.volume, fp);
        afp_server_reconnect_end(fake.server);
        free(fp);
        fp = NULL;

        if (closes_kept(&fake) != 1) {
            ret = 3;
        } else if (ml_utime(&fake.volume, "/f", &times) != 0
                   || ml_utime(&fake.volume, "/f", &times) != 0) {
            ret = 4;
        } else if (afp_fake_server_count(&fake, afpCloseFork) != 1
                   || closes_kept(&fake) != 0) {
            ret = 5;
        }
    }

    if (fp != NULL) {
        (void) ml_close(&fake.volume, fp);
        free(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A quantum whose request cannot leave fails its write alone
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_quantum_that_cannot_leave_fails_its_write(void)
{
    static const char data[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0
            || !afp_server_reconnect_try_begin(fake.server)) {
        ret = 2;
    } else {
        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp) != -EIO) {
            ret = 3;
        }

        afp_server_reconnect_end(fake.server);

        if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                         != (int) sizeof(data)
                         || ml_fsync(&fake.volume, fp) != 0)) {
            ret = 4;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 5;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 6;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write that fails after filling held bytes leaves none of its own
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_write_leaves_none_of_its_bytes(void)
{
    static const char data[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        /* The fork's requests are refused as another session's. */
        fp->session++;

        if (ml_write(&fake.volume, data, 100, 0, 0, fp) != 100
                || written_out(&fake, afpWriteExt) != 0) {
            ret = 3;
        } else if (ml_write(&fake.volume, data, sizeof(data), 100, 0, fp)
                   != -EIO) {
            ret = 4;
        } else if (ml_getattr_fresh(&fake.volume, "/f", &st) != 0
                   || st.st_size != 100) {
            ret = 5;
        }

        fp->session--;

        if (ret == 0 && ml_fsync(&fake.volume, fp) != 0) {
            ret = 6;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 1
                     || !length_becomes(&fake, 100, 0))) {
        ret = 8;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief No request overtakes a file's bytes that cannot leave
 *
 * The fork's requests are refused as another session's; the path's are not.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_no_request_overtakes_bytes_that_cannot_leave(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct utimbuf times = { 1700000000, 1700000000 };
    int wrote;
    int then;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        fp->session++;

        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                != (int) sizeof(data)
                || written_out(&fake, afpWriteExt) != 0) {
            ret = 3;
        } else if (ml_utime(&fake.volume, "/f", &times) != -EIO
                   || afp_fake_server_count(&fake, afpSetFileDirParms) != 0) {
            ret = 4;
        }

        fp->session--;

        if (ret == 0 && ml_utime(&fake.volume, "/f", &times) != 0) {
            ret = 5;
        }
    }

    wrote = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    then = afp_fake_server_request_of(&fake, afpSetFileDirParms, 0);

    if (ret == 0 && (wrote < 0 || then < 0 || wrote > then)) {
        ret = 6;
    }

    return finish(&fake, fp, 0, 7, ret);
}

/*!
 * @brief A write on a session marked for its sleep waits for the server
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_session_going_to_sleep_writes_through(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        (void) afp_server_mark_suspended(fake.server);

        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                != (int) sizeof(data)
                || __atomic_load_n(&fake.data_length, __ATOMIC_RELAXED)
                != sizeof(data)) {
            ret = 3;
        }

        afp_server_set_suspended(fake.server, 0);

        if (ret == 0 && ml_write(&fake.volume, data, sizeof(data),
                                 sizeof(data), 0, fp) != (int) sizeof(data)) {
            ret = 4;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 5;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpWriteExt) != 2) {
        ret = 6;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A suspend of a session that sleeps fails and leaves its mark
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_suspend_of_a_sleeping_session_keeps_its_mark(void)
{
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->connect_state = SERVER_STATE_DISCONNECTED;
    afp_server_set_suspended(fake.server, 1);

    if (afp_server_suspend(fake.server) != -1) {
        ret = 2;
    } else if (!afp_server_is_suspended(fake.server)) {
        ret = 3;
    }

    fake.server->connect_state = SERVER_STATE_CONNECTED;
    afp_server_set_suspended(fake.server, 0);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A suspend sends what the open files hold before the session sleeps
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_suspend_sends_what_files_hold(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int wrote;
    int slept;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The suspend finds the volume among its server's. */
    fake.volume.attached = AFP_VOLUME_ATTACHED;
    fake.server->volumes = &fake.volume;
    fake.server->num_volumes = 1;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (write_held(&fake, fp, data, sizeof(data), 0)
               != (int) sizeof(data)
               || written_out(&fake, afpWriteExt) != 0) {
        ret = 3;
    } else if (afp_server_suspend(fake.server) != 0) {
        ret = 4;
    }

    wrote = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    slept = afp_fake_server_request_of(&fake, afpZzzzz, 0);

    if (ret == 0 && (wrote < 0 || slept < wrote
                     || !length_becomes(&fake, sizeof(data), 0))) {
        ret = 5;
    }

    fake.server->volumes = NULL;
    fake.server->num_volumes = 0;

    /* The close fails on the session that sleeps. */
    if (fp != NULL) {
        ml_close(&fake.volume, fp);
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A suspend sleeps beside a file whose write the server refused
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_suspend_sleeps_beside_a_failed_file(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The suspend finds the volume among its server's. */
    fake.volume.attached = AFP_VOLUME_ATTACHED;
    fake.server->volumes = &fake.volume;
    fake.server->num_volumes = 1;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data)
               || ml_fsync(&fake.volume, fp) != -ENOSPC) {
        ret = 3;
    } else if (afp_server_suspend(fake.server) != 0
               || !afp_server_is_suspended(fake.server)) {
        ret = 4;
    } else if (afp_fake_server_count(&fake, afpZzzzz) != 1
               || afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 5;
    }

    fake.server->volumes = NULL;
    fake.server->num_volumes = 0;

    /* The close fails on the session that sleeps. */
    if (fp != NULL) {
        ml_close(&fake.volume, fp);
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A volume has bytes that may still leave until their fork fails
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_bytes_that_may_leave_end_with_a_failure(void)
{
    static const char data[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int logged = __atomic_load_n(&failed_writes_logged, __ATOMIC_ACQUIRE);
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0
            || write_behind_pending(&fake.volume)) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data)
               || afp_fake_server_wait_held(&fake) != 0
               || ml_write(&fake.volume, data, 100, QUANTUM, 0, fp) != 100
               || !write_behind_pending(&fake.volume)) {
        ret = 3;
    } else {
        afp_fake_server_release(&fake);

        /* The fork's failure is in the log once its reply is taken. */
        for (int waited = 0; waited <= 2000
                && __atomic_load_n(&failed_writes_logged, __ATOMIC_ACQUIRE)
                == logged; waited += 5) {
            nanosleep(&step, NULL);
        }

        if (__atomic_load_n(&failed_writes_logged, __ATOMIC_ACQUIRE)
                != logged + 1) {
            ret = 4;
        } else if (write_behind_pending(&fake.volume)
                   || afp_fake_server_count(&fake, afpWriteExt) != 1) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);
    return finish(&fake, fp, -ENOSPC, 6, ret);
}

/*! A suspend made on a thread of its own */
struct other_suspend {
    struct afp_server *server;
    int result;
};

/*!
 * @brief Suspend a server's session, as another thread does
 *
 * @param[in,out] arg  the suspend, whose result receives the call's
 * @returns NULL
 */
static void *suspend_apart(void *arg)
{
    struct other_suspend *o = arg;
    o->result = afp_server_suspend(o->server);
    return NULL;
}

/*!
 * @brief A suspend beside one on its way fails at once and sends nothing
 *
 * While the first suspend's FPZzzzz waits for the server the mark is its own.
 * A resume fails too, and leaves the connection and that request as they are.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_suspend_beside_another_fails_at_once(void)
{
    struct afp_fake_server fake;
    struct other_suspend first;
    char mesg[MAX_ERROR_LEN];
    unsigned int l = 0;
    pthread_t thread;
    unsigned short sent;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpZzzzz;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    first.server = fake.server;
    first.result = -2;

    if (pthread_create(&thread, NULL, suspend_apart, &first) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else {
        sent = fake.server->lastrequestid;
        memset(mesg, 0, sizeof(mesg));

        if (afp_server_suspend(fake.server) != -1) {
            ret = 4;
        } else if (fake.server->lastrequestid != sent) {
            ret = 5;
        } else if (!afp_server_is_suspended(fake.server)) {
            ret = 6;
        } else if (afp_server_resume(fake.server, mesg, &l, sizeof(mesg)) == 0
                   || fake.server->lastrequestid != sent
                   || !afp_server_is_suspended(fake.server)) {
            ret = 8;
        }
    }

    afp_fake_server_release(&fake);
    pthread_join(thread, NULL);

    if (ret == 0 && (first.result != 0
                     || !afp_server_is_suspended(fake.server))) {
        ret = 7;
    }

    afp_server_set_suspended(fake.server, 0);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write that does not continue held bytes sends them first
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_elsewhere_sends_held_bytes_first(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int first;
    int second;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    keep_written(&fake);

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (write_held(&fake, fp, pattern + 3 * QUANTUM, 10, 3 * QUANTUM)
               != 10
               || ml_write(&fake.volume, pattern, 100, 0, 0, fp) != 100) {
        ret = 3;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 4;
    }

    first = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    second = afp_fake_server_request_of(&fake, afpWriteExt, 1);

    /* The held bytes' request came first, the write's own second. */
    if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                     || afp_fake_server_value_of(&fake, first, 4)
                     != 3 * QUANTUM
                     || afp_fake_server_value_of(&fake, second, 4) != 0)) {
        ret = 6;
    }

    free(fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && (memcmp(received, pattern, 100) != 0
                     || memcmp(received + 3 * QUANTUM, pattern + 3 * QUANTUM,
                               10) != 0
                     || received[3 * QUANTUM + 10] != 0)) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A write dropped for its request ID is taken off with no further call
 *
 * The stat's request is given the held write's ID, which drops the write.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_dropped_for_its_id_tells_its_fork(void)
{
    static const char data[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->dsi_default_timeout = 1;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data)
               || afp_fake_server_wait_held(&fake) != 0
               || afp_fake_server_queued(&fake) != 1) {
        ret = 3;
    } else {
        pthread_mutex_lock(&fake.server->request_queue_mutex);
        fake.server->lastrequestid =
            (unsigned short)(fake.server->command_requests->requestid - 1);
        pthread_mutex_unlock(&fake.server->request_queue_mutex);

        /* The server reads nothing past the held write: the stat times out. */
        if (ml_getattr_fresh(&fake.volume, "/other", &st) == 0) {
            ret = 4;
        } else if (!afp_fake_server_queued_becomes(&fake, 0)) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);
    /* The fork failed with its write. */
    return finish(&fake, fp, -EIO, 6, ret);
}

/*!
 * @brief The tender waits for no reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_tender_waits_for_no_reply(void)
{
    struct afp_fake_server fake;
    struct write_call first;
    struct write_call second;
    pthread_t writer;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    fake.hold = afpWriteExt;
    fake.hold_skip = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    first.fake = &fake;
    first.count = 2;
    first.offsets[1] = QUANTUM;
    second.fake = &fake;
    second.count = 1;
    second.offsets[0] = 2 * QUANTUM;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &first.fp) != 0) {
        ret = 2;
    } else {
        second.fp = first.fp;
        (void) write_quanta(&first);

        /* One write is left once the first reply is taken: by the tender,
         * or by the second write where the reply came before it. */
        if (first.result != 0 || afp_fake_server_wait_held(&fake) != 0
                || !afp_fake_server_queued_becomes(&fake, 1)) {
            ret = 3;
        } else if (pthread_create(&writer, NULL, write_quanta, &second) != 0) {
            ret = 4;
        } else {
            for (int waited = 0; waited < 2000
                    && !__atomic_load_n(&second.done, __ATOMIC_ACQUIRE);
                    waited += 5) {
                nanosleep(&step, NULL);
            }

            if (!__atomic_load_n(&second.done, __ATOMIC_ACQUIRE)) {
                ret = 5;
            }

            afp_fake_server_release(&fake);
            pthread_join(writer, NULL);

            if (ret == 0 && second.result != 0) {
                ret = 6;
            }
        }
    }

    afp_fake_server_release(&fake);
    return finish(&fake, first.fp, 0, 7, ret);
}

/* One file more than a drain takes without an allocation, to run one */
#define HELD_FILES 65

/*!
 * @brief A shutdown notice sends what each file holds, once
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_shutdown_notice_sends_each_file_once(void)
{
    static const char data[10];
    const struct timespec slow = { 0, 10 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp[HELD_FILES];
    struct stat st;
    char path[16];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(fp, 0, sizeof(fp));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The notice finds the volume among its server's. */
    fake.volume.attached = AFP_VOLUME_ATTACHED;
    fake.server->volumes = &fake.volume;
    fake.server->num_volumes = 1;

    for (int i = 0; ret == 0 && i < HELD_FILES; i++) {
        snprintf(path, sizeof(path), "/f%d", i);

        if (ml_open(&fake.volume, path, O_WRONLY, &fp[i]) != 0
                || write_held(&fake, fp[i], data, sizeof(data), 0)
                != (int) sizeof(data)) {
            ret = 2;
        }
    }

    if (ret == 0 && written_out(&fake, afpWriteExt) != 0) {
        ret = 3;
    }

    /* The notice goes ahead of the answer to a stat of another file. */
    fake.notice_on = afpGetFileDirParms;

    if (ret == 0 && ml_getattr_fresh(&fake.volume, "/other", &st) != 0) {
        ret = 4;
    }

    /* The notice's thread reads the volume until it ends the connection,
     * which no close then makes again. */
    for (int waited = 0; waited < 10000
            && __atomic_load_n(&fake.server->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_DISCONNECTED; waited += 10) {
        nanosleep(&slow, NULL);
    }

    if (ret == 0 && (written_out(&fake, afpWriteExt) != HELD_FILES
                     || write_behind_pending(&fake.volume))) {
        ret = 5;
    }

    if (ret == 0
            && __atomic_load_n(&fake.server->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_DISCONNECTED) {
        ret = 6;
    }

    afp_server_set_suspended(fake.server, 1);
    fake.server->volumes = NULL;
    fake.server->num_volumes = 0;

    /* The closes fail on the ended connection. */
    for (int i = 0; i < HELD_FILES; i++) {
        if (fp[i] != NULL) {
            ml_close(&fake.volume, fp[i]);
        }

        free(fp[i]);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A writer that waits for a reply holds no other fork's bytes
 *
 * The writer waits with its fork's lock; the tender sends the other's bytes.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_waiting_writer_holds_no_other_fork(void)
{
    static const char data[10];
    struct afp_fake_server fake;
    struct write_call call;
    struct afp_file_info *b = NULL;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;
    fake.hold = afpWriteExt;

    if (start(&fake, 1) != 0) {
        return 1;
    }

    call.fake = &fake;
    call.count = 2;
    call.offsets[1] = QUANTUM;

    if (ml_open(&fake.volume, "/a", O_WRONLY, &call.fp) != 0
            || ml_open(&fake.volume, "/b", O_WRONLY, &b) != 0
            || write_held(&fake, call.fp, data, sizeof(data), 3 * QUANTUM)
            != (int) sizeof(data)
            || write_held(&fake, b, data, sizeof(data), 0)
            != (int) sizeof(data)) {
        ret = 2;
    } else if (pthread_create(&thread, NULL, write_quanta, &call) != 0) {
        ret = 3;
    } else {
        if (afp_fake_server_wait_held(&fake) != 0
                || !afp_fake_server_queued_becomes(&fake, 1)) {
            ret = 4;
        } else {
            /* The tender passes its forks, as after a reconnect. */
            write_behind_wake(fake.server);

            if (!afp_fake_server_queued_becomes(&fake, 2)
                    || !written_becomes(&fake, afpWriteExt, 2)) {
                ret = 5;
            }
        }

        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && call.result != 0) {
            ret = 6;
        }
    }

    if (call.fp != NULL && ml_close(&fake.volume, call.fp) != 0 && ret == 0) {
        ret = 7;
    }

    if (b != NULL && ml_close(&fake.volume, b) != 0 && ret == 0) {
        ret = 8;
    }

    free(call.fp);
    free(b);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A full replay cache fails no write
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_full_replay_cache_fails_no_write(void)
{
    struct afp_fake_server fake;
    struct write_call call;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    keep_written(&fake);
    fake.server->supports_replay_cache = 1;
    fake.server->replay_cache_size = 2;
    call.fake = &fake;
    call.count = 4;

    for (int i = 0; i < call.count; i++) {
        call.offsets[i] = (off_t) i * QUANTUM;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &call.fp) != 0) {
        ret = 2;
    } else if (pthread_create(&thread, NULL, write_quanta, &call) != 0) {
        ret = 3;
    } else {
        if (afp_fake_server_wait_held(&fake) != 0
                || !afp_fake_server_refused_for_room(&fake)
                || afp_fake_server_queued(&fake) != 2) {
            ret = 4;
        }

        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && call.result != 0) {
            ret = 5;
        }
    }

    if (call.fp != NULL && ml_close(&fake.volume, call.fp) != 0 && ret == 0) {
        ret = 6;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpWriteExt) != 4) {
        ret = 7;
    }

    free(call.fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && memcmp(received, pattern, sizeof(received)) != 0) {
        ret = 8;
    }

    return ret;
}

/* A quantum written to each of two files in turn, on a thread of its own */
struct two_files_call {
    struct afp_fake_server *fake;
    struct afp_file_info *fp[2];
    int result[2];      /*!< what each write returned */
};

/*!
 * @brief Write a quantum to a call's first file, then to its second
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *write_two_files(void *arg)
{
    struct two_files_call *c = arg;

    for (int i = 0; i < 2; i++) {
        c->result[i] = ml_write(&c->fake->volume, pattern, QUANTUM, 0, 0,
                                c->fp[i]);
    }

    return NULL;
}

/*!
 * @brief A write refused for a full replay cache goes out, its writer waiting
 *
 * Its fork has no write on its way whose reply the writer could take.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_write_waits_for_its_reply(void)
{
    struct afp_fake_server fake;
    struct two_files_call call;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->supports_replay_cache = 1;
    fake.server->replay_cache_size = 1;
    call.fake = &fake;

    if (ml_open(&fake.volume, "/a", O_WRONLY, &call.fp[0]) != 0
            || ml_open(&fake.volume, "/b", O_WRONLY, &call.fp[1]) != 0) {
        ret = 2;
    } else if (pthread_create(&thread, NULL, write_two_files, &call) != 0) {
        ret = 3;
    } else {
        if (afp_fake_server_wait_held(&fake) != 0
                || !afp_fake_server_refused_for_room(&fake)
                || !afp_fake_server_queued_becomes(&fake, 2)) {
            ret = 4;
        }

        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && (call.result[0] != QUANTUM
                         || call.result[1] != QUANTUM)) {
            ret = 5;
        }
    }

    for (int i = 0; i < 2; i++) {
        if (call.fp[i] != NULL && ml_close(&fake.volume, call.fp[i]) != 0
                && ret == 0) {
            ret = 6;
        }

        free(call.fp[i]);
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpWriteExt) != 2) {
        ret = 7;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A request given up frees its replay cache place for held bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_request_given_up_frees_its_place_for_held_bytes(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *a = NULL;
    struct afp_file_info *b = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.number_forks = 1;
    fake.cnid_by_name = 1;
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->supports_replay_cache = 1;
    fake.server->replay_cache_size = 1;
    fake.server->dsi_default_timeout = 1;

    if (ml_open(&fake.volume, "/a", O_WRONLY, &a) != 0
            || ml_open(&fake.volume, "/b", O_WRONLY, &b) != 0) {
        ret = 2;
    } else if (write_held(&fake, a, data, sizeof(data), 0)
               != (int) sizeof(data)) {
        ret = 3;
    } else {
        /* The tender sends the first file's bytes, as its own request. */
        write_behind_wake(fake.server);

        if (afp_fake_server_wait_held(&fake) != 0
                || write_held(&fake, b, data, sizeof(data), 0)
                != (int) sizeof(data)) {
            ret = 4;
        } else {
            write_behind_wake(fake.server);

            if (!afp_fake_server_refused_for_room(&fake)
                    || written_out(&fake, afpWriteExt) != 1) {
                ret = 5;
            }
        }
    }

    /* The close gives up the write, after its second, and fails with it. */
    if (a != NULL) {
        (void) ml_close(&fake.volume, a);
    }

    /* The tender, woken for the place given up, writes on its own thread. */
    for (int tries = 0; ret == 0 && written_out(&fake, afpWriteExt) != 2
            && tries < 400; tries++) {
        nanosleep(&step, NULL);
    }

    if (ret == 0 && written_out(&fake, afpWriteExt) != 2) {
        ret = 6;
    }

    afp_fake_server_release(&fake);

    /* The second file's reply is taken before its close looks for it. */
    if (ret == 0 && !afp_fake_server_queued_becomes(&fake, 0)) {
        ret = 7;
    }

    if (b != NULL && ml_close(&fake.volume, b) != 0 && ret == 0) {
        ret = 8;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpWriteExt) != 2) {
        ret = 9;
    }

    free(a);
    free(b);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Short writes join into a larger quantum, whole ones leave as they came
 *
 * @param[in] whole  1 for writes of a mebibyte, the most Linux hands a mount
 *                   in one call, 0 for writes of half of one
 * @returns 0, or the number of the step that failed
 */
static int utest_writes_under_a_larger_quantum(int whole)
{
    static const char data[1048576];
    /* A mebibyte and seven pages, as Netatalk grows one for its link. */
    const uint64_t quantum = 1077248;
    const size_t each = whole ? sizeof(data) : sizeof(data) / 2;
    const int writes = whole ? 2 : 4;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int first;
    int second;
    int third;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.max_request = 1077248 + 64;
    /* The first write's answer waits for the test, the later ones' do not. */
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->quantum = (unsigned int) quantum;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    }

    for (int i = 0; ret == 0 && i < writes; i++) {
        if (ml_write(&fake.volume, data, each, (off_t) i * (off_t) each, 0,
                     fp) != (int) each
                || (i == 0 && afp_fake_server_wait_held(&fake) != 0)) {
            ret = 3;
        }
    }

    if (ret == 0 && !afp_fake_server_count_becomes(&fake, afpWriteExt, 2)) {
        ret = 4;
    }

    first = afp_fake_server_request_of(&fake, afpWriteExt, 0);
    second = afp_fake_server_request_of(&fake, afpWriteExt, 1);

    /* The second request is the next mebibyte as it came, or the quantum
     * that three writes filled behind the first. */
    if (ret == 0 && (afp_fake_server_value_of(&fake, first, 12) != each
                     || afp_fake_server_value_of(&fake, second, 4) != each
                     || afp_fake_server_value_of(&fake, second, 12)
                     != (whole ? each : quantum))) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 5;
    }

    third = afp_fake_server_request_of(&fake, afpWriteExt, 2);

    /* The close sent the rest past the quantum; whole writes left none. */
    if (ret == 0 && afp_fake_server_count(&fake, afpWriteExt)
            != (whole ? 2U : 3U)) {
        ret = 6;
    } else if (ret == 0 && !whole
               && afp_fake_server_value_of(&fake, third, 4)
               != each + quantum) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The last bytes of a burst reach the server with no further call
 *
 * They leave at the first write's reply, whichever thread is at the fork then.
 *
 * @param[in] bursts  how many bursts: the shorter their calls, the more it
 *                    takes to meet a reply at every point of a call
 * @param[in] later   the writes that follow a burst's first 10 bytes
 * @param[in] size    the size of each: with a mebibyte to copy, most bursts'
 *                    first reply comes while that call copies
 * @returns 0, or the number of the step that failed
 */
static int utest_a_bursts_last_bytes_leave_with_no_call(int bursts, int later,
                                                        size_t size)
{
    static const char data[1048576 - 4096];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    size_t length = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.max_request = 1048576 + 64;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    fake.server->quantum = 1048576;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    }

    for (int burst = 0; ret == 0 && burst < bursts; burst++) {
        if (ml_write(&fake.volume, data, 10, (off_t) length, 0, fp) != 10) {
            ret = 3;
        }

        length += 10;

        for (int i = 0; ret == 0 && i < later; i++) {
            if (ml_write(&fake.volume, data, size, (off_t) length, 0, fp)
                    != (int) size) {
                ret = 3;
            }

            length += size;
        }

        if (ret == 0 && (!length_becomes(&fake, length, 2000)
                         || !afp_fake_server_queued_becomes(&fake, 0))) {
            ret = 4;
        }
    }

    return finish(&fake, fp, 0, 5, ret);
}

/*!
 * @brief Bytes a close cannot send go with the fork, and none leaves afterwards
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_bytes_a_close_cannot_send_go_with_the_fork(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (write_held(&fake, fp, data, sizeof(data), 0)
               != (int) sizeof(data)
               || !afp_server_reconnect_try_begin(fake.server)) {
        ret = 3;
    } else {
        if (ml_close(&fake.volume, fp) != -EIO) {
            ret = 4;
        }

        afp_server_reconnect_end(fake.server);
        write_behind_wake(fake.server);
        free(fp);
        fp = NULL;

        /* Two requests the server answers, behind any the tender sent. */
        if (ret == 0 && (ml_getattr_fresh(&fake.volume, "/other", &st) != 0
                         || ml_getattr_fresh(&fake.volume, "/other", &st)
                         != 0)) {
            ret = 5;
        } else if (ret == 0 && written_out(&fake, afpWriteExt) != 0) {
            ret = 6;
        }
    }

    if (fp != NULL) {
        ml_close(&fake.volume, fp);
        free(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write the server takes short fails the fork for want of space
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_short_write_is_a_full_volume(void)
{
    static const char data[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* As a server whose volume fills inside a write: short, no error. */
    fake.write_short = 100;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data)) {
        ret = 3;
    } else if (ml_fsync(&fake.volume, fp) != -ENOSPC) {
        ret = 4;
    }

    return finish(&fake, fp, -ENOSPC, 5, ret);
}

/* A flush made on a thread of its own */
struct flush_call {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;
    int result;
    int done;           /*!< whether the flush returned; read atomically */
};

/*!
 * @brief Flush a call's fork
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *flush_fork(void *arg)
{
    struct flush_call *c = arg;
    c->result = ml_fsync(&c->fake->volume, c->fp);
    __atomic_store_n(&c->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief A refused write leaves the later writes' replies to be read
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refusal_gives_no_reply_up(void)
{
    const struct timespec settle = { 0, 200 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct flush_call call;
    pthread_t thread;
    int logged = __atomic_load_n(&failed_writes_logged, __ATOMIC_ACQUIRE);
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;
    fake.hold_skip = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    call.fake = &fake;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &call.fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, pattern, 4 * QUANTUM, 0, 0, call.fp)
               != 4 * QUANTUM) {
        ret = 3;
    }

    if (ret == 0 && (afp_fake_server_wait_held(&fake) != 0
                     || pthread_create(&thread, NULL, flush_fork, &call)
                     != 0)) {
        ret = 4;
    } else if (ret == 0) {
        nanosleep(&settle, NULL);

        /* A flush that went past its drain has returned or sent its sync. */
        if (__atomic_load_n(&call.done, __ATOMIC_ACQUIRE)
                || written_out(&fake, afpSyncFork) != 0) {
            ret = 9;
        }

        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && call.result != -ENOSPC) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);

    if (call.fp != NULL && ml_close(&fake.volume, call.fp) != -ENOSPC
            && ret == 0) {
        ret = 7;
    }

    /* The close's reply follows every write's: each found its request. */
    if (ret == 0 && fake.server->stats.runt_packets != 0) {
        ret = 6;
    }

    /* One line, however many of the fork's writes failed. */
    if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 4
                     || __atomic_load_n(&failed_writes_logged,
                                        __ATOMIC_ACQUIRE) != logged + 1)) {
        ret = 8;
    }

    free(call.fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/* The writes a stat races, each flushed: enough for a stat that could miss
 * one to miss one in every run */
#define RACED_WRITES 5000

/* A thread that writes at its file's end and flushes, over and over */
struct flushing_writer {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;
    uint64_t reached;   /*!< the end of the last write that returned */
    int done;
    int failed;
};

/*!
 * @brief Write 100 bytes at the file's end twice and flush, RACED_WRITES times
 *
 * The second 100 bytes find the first on their way, and are held.
 *
 * @param[in,out] arg  the writer
 * @returns NULL
 */
static void *write_and_flush(void *arg)
{
    static const char data[100];
    struct flushing_writer *w = arg;

    for (int i = 0; i < RACED_WRITES && !w->failed; i++) {
        off_t at = (off_t) i * 2 * (off_t) sizeof(data);

        if (ml_write(&w->fake->volume, data, sizeof(data), at, 0, w->fp)
                != (int) sizeof(data)
                || ml_write(&w->fake->volume, data, sizeof(data),
                            at + (off_t) sizeof(data), 0, w->fp)
                != (int) sizeof(data)) {
            w->failed = 1;
        } else {
            __atomic_store_n(&w->reached,
                             (uint64_t)(i + 1) * 2 * sizeof(data),
                             __ATOMIC_RELEASE);
            w->failed = ml_fsync(&w->fake->volume, w->fp) != 0;
        }
    }

    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief No stat shows less than a write that had returned before it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_shows_every_returned_write(void)
{
    struct afp_fake_server fake;
    struct flushing_writer w;
    struct stat st;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&w, 0, sizeof(w));

    if (start(&fake, 4) != 0) {
        return 1;
    }

    w.fake = &fake;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &w.fp) != 0) {
        ret = 2;
    } else if (pthread_create(&thread, NULL, write_and_flush, &w) != 0) {
        ret = 3;
    } else {
        while (!__atomic_load_n(&w.done, __ATOMIC_ACQUIRE)) {
            uint64_t reached = __atomic_load_n(&w.reached, __ATOMIC_ACQUIRE);

            if (ml_getattr_fresh(&fake.volume, "/f", &st) != 0) {
                ret = 4;
            } else if ((uint64_t) st.st_size < reached && ret == 0) {
                ret = 5;
            }
        }

        pthread_join(thread, NULL);

        if (ret == 0 && w.failed) {
            ret = 6;
        }
    }

    return finish(&fake, w.fp, 0, 7, ret);
}

/*!
 * @brief No listing shows a file shorter than a write that returned before it
 *
 * A listing sends no bytes first: a flush's bytes may land after its answer.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_shows_every_returned_write(void)
{
    struct afp_fake_server fake;
    struct flushing_writer w;
    struct afp_listing l;
    char path[112];
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&w, 0, sizeof(w));
    fake.listing_entries = 1;
    fake.listing_page = 200;
    fake.listing_lengths = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    afp_fake_server_list_dir(&fake, path, sizeof(path));
    w.fake = &fake;

    if (ml_open(&fake.volume, path, O_WRONLY, &w.fp) != 0) {
        ret = 2;
    } else if (pthread_create(&thread, NULL, write_and_flush, &w) != 0) {
        ret = 3;
    } else {
        while (!__atomic_load_n(&w.done, __ATOMIC_ACQUIRE)) {
            uint64_t reached = __atomic_load_n(&w.reached, __ATOMIC_ACQUIRE);
            memset(&l, 0, sizeof(l));

            if (ml_list_directory(&fake.volume, "/dir", &l) != 0
                    || l.count != 1) {
                ret = 4;
            } else if (l.entries[0].size < reached && ret == 0) {
                ret = 5;
            }

            afp_listing_free(&l);
        }

        pthread_join(thread, NULL);

        if (ret == 0 && w.failed) {
            ret = 6;
        }
    }

    return finish(&fake, w.fp, 0, 7, ret);
}

/* Files in hundreds of listing replies, fewer than the directory cache keeps */
#define LISTED_FILES 6000

/* A listing made on a thread of its own */
struct listing_call {
    struct afp_fake_server *fake;
    struct afp_listing l;
    int result;
    int ended;          /*!< whether the listing returned; read atomically */
};

/*!
 * @brief List the fake server's folder
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *list_folder(void *arg)
{
    struct listing_call *c = arg;
    c->result = ml_list_directory(&c->fake->volume, "/dir", &c->l);
    __atomic_store_n(&c->ended, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief A listing asks the server again about no file but one that changed
 *
 * With no fork left it asks about a file closed meanwhile, if it shows it.
 *
 * @param[in] other  0 for the folder's first file; 1 for a file it does not
 *                   list, then removed: later records start from its change
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_beside_a_close(int other)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct listing_call call;
    struct afp_file_info *fp = NULL;
    char name[101];
    char path[112] = "/other";
    pthread_t thread;
    uint64_t asked;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.listing_entries = LISTED_FILES;
    fake.listing_page = 30;
    fake.listing_lengths = 1;
    /* The listing's second reply waits for the test. */
    fake.hold = afpEnumerateExt2;
    fake.hold_skip = 1;
    fake.hold_aside = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    afp_fake_server_list_dir(&fake, NULL, 0);
    afp_fake_server_listed_name(name, 1, 6);
    call.fake = &fake;

    if (!other) {
        /* The first listed file's node ID, in the server's answer about it. */
        fake.params_cnid = 1001;
        snprintf(path, sizeof(path), "/dir/%s", name);
    }

    if (pthread_create(&thread, NULL, list_folder, &call) != 0) {
        ret = 2;
    } else {
        /* The first reply, which holds the first file's entry, is answered. */
        if (afp_fake_server_wait_held(&fake) != 0
                || ml_open(&fake.volume, path, O_WRONLY, &fp) != 0
                || ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                != (int) sizeof(data)) {
            ret = 3;
        }

        if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
            ret = 3;
        }

        if (ret == 0 && other && ml_unlink(&fake.volume, path) != 0) {
            ret = 3;
        }

        if (ret == 0 && __atomic_load_n(&call.ended, __ATOMIC_ACQUIRE)) {
            ret = 6;
        }

        free(fp);
        asked = written_out(&fake, afpGetFileDirParms);
        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && (call.result != 0 || call.l.count != LISTED_FILES)) {
            ret = 4;
        } else if (ret == 0 && other
                   && written_out(&fake, afpGetFileDirParms) != asked) {
            ret = 5;
        }

        if (ret == 0 && !other) {
            const struct afp_dirent *first = &call.l.entries[0];

            if (strcmp(afp_dirent_name(&call.l, first), name) != 0) {
                ret = 4;
            } else if (first->size < sizeof(data)) {
                ret = 5;
            }
        }

        afp_listing_free(&call.l);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A listing shows the bytes a fork holds and sends none of them
 *
 * A fork under another spelling of the name is the file's by its node ID.
 *
 * @param[in] spelled  1 for a fork opened under another spelling
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_shows_held_bytes(int spelled)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_listing l;
    char path[112];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 200;
    fake.listing_lengths = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    afp_fake_server_list_dir(&fake, path, sizeof(path));

    if (spelled) {
        path[5] = 'E';
    }

    if (ml_open(&fake.volume, path, O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (write_held(&fake, fp, data, sizeof(data), 0)
               != (int) sizeof(data)) {
        ret = 3;
    } else {
        if (ml_list_directory(&fake.volume, "/dir", &l) != 0
                || l.count != 1 || l.entries[0].size != sizeof(data)) {
            ret = 4;
        } else if (written_out(&fake, afpWriteExt) != 0) {
            ret = 5;
        }

        afp_listing_free(&l);
    }

    return finish(&fake, fp, 0, 6, ret);
}

/*!
 * @brief A stat shows the bytes a fork holds that cannot leave
 *
 * @param[in] path   the stat's path: the fork's, or another spelling of it
 * @param[in] other  1 for a fork whose node ID is not its name's file's
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_shows_held_bytes(const char *path, int other)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.cnid_by_name = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        /* The fork's requests are refused as another session's. */
        fp->session++;
        fp->cnid += other;

        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                != (int) sizeof(data)
                || ml_getattr_fresh(&fake.volume, path, &st) != 0
                || st.st_size != (off_t)(other ? 0 : sizeof(data))) {
            ret = 4;
        } else if (written_out(&fake, afpWriteExt) != 0) {
            ret = 5;
        }

        fp->session--;
    }

    return finish(&fake, fp, 0, 6, ret);
}

/*!
 * @brief A fork that failed gives its file no length
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_fork_gives_its_file_no_length(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_listing l;
    char path[112];
    uint64_t shown = 1;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 200;
    fake.listing_lengths = 1;
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    afp_fake_server_list_dir(&fake, path, sizeof(path));

    if (ml_open(&fake.volume, path, O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        if (ml_write(&fake.volume, pattern, QUANTUM, 0, 0, fp) != QUANTUM
                || afp_fake_server_wait_held(&fake) != 0
                || ml_write(&fake.volume, pattern, 100, QUANTUM, 0, fp)
                != 100) {
            ret = 3;
        }

        if (ret == 0 && written_out(&fake, afpWriteExt) != 1) {
            ret = 7;
        }

        afp_fake_server_release(&fake);

        if (ret == 0 && !afp_fake_server_queued_becomes(&fake, 0)) {
            ret = 4;
        }

        /* The fork has its failure a moment after the queue empties. */
        for (int tries = 0; ret == 0 && shown != 0 && tries < 400; tries++) {
            if (ml_list_directory(&fake.volume, "/dir", &l) != 0
                    || l.count != 1) {
                ret = 5;
            } else {
                shown = l.entries[0].size;
            }

            afp_listing_free(&l);
            nanosleep(&step, NULL);
        }

        if (ret == 0 && shown != 0) {
            ret = 5;
        }
    }

    return finish(&fake, fp, -ENOSPC, 6, ret);
}

/*!
 * @brief A listing asked for before a fork's bytes landed shows them
 *
 * The open fork noted the landing: the server is not asked about the file.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_shows_bytes_landed_meanwhile(void)
{
    static const char data[100];
    struct afp_fake_server fake;
    struct listing_call call;
    struct afp_file_info *fp = NULL;
    char path[112];
    pthread_t thread;
    uint64_t asked = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.listing_entries = LISTED_FILES;
    fake.listing_page = 30;
    fake.listing_lengths = 1;
    /* The listing's second reply waits for the test. */
    fake.hold = afpEnumerateExt2;
    fake.hold_skip = 1;
    fake.hold_aside = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    afp_fake_server_list_dir(&fake, path, sizeof(path));
    call.fake = &fake;

    if (ml_open(&fake.volume, path, O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (write_held(&fake, fp, data, sizeof(data), 0)
               != (int) sizeof(data)) {
        ret = 3;
    }

    asked = written_out(&fake, afpGetFileDirParms);

    if (ret == 0 && pthread_create(&thread, NULL, list_folder, &call) != 0) {
        ret = 4;
    }

    if (ret == 0) {
        /* The first reply, which holds the file's entry, is answered, and
         * the flush lands the bytes while the second waits. */
        if (afp_fake_server_wait_held(&fake) != 0
                || ml_fsync(&fake.volume, fp) != 0) {
            ret = 5;
        } else if (__atomic_load_n(&call.ended, __ATOMIC_ACQUIRE)) {
            ret = 10;
        }

        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && (call.result != 0 || call.l.count != LISTED_FILES)) {
            ret = 6;
        } else if (ret == 0 && call.l.entries[0].size < sizeof(data)) {
            ret = 7;
        } else if (ret == 0
                   && written_out(&fake, afpGetFileDirParms) != asked + 1) {
            /* The listing asked for its folder's count, and no more. */
            ret = 9;
        }

        afp_listing_free(&call.l);
    }

    return finish(&fake, fp, 0, 8, ret);
}

/* What follows the 200 bytes of utest_a_listing_beside_a_shorter_write() */
enum shorter_write {
    SHORTER_HELD,           /* 50 bytes whose requests are refused */
    SHORTER_LANDS,          /* 50 bytes that land */
    SHORTER_AFTER_A_CUT,    /* a truncation to nothing, then 50 held bytes */
    SHORTER_CUT_REFUSED,    /* a truncation the server refuses, no bytes */
    SHORTER_RESOURCE_CUT,   /* a truncation of the resource fork, no bytes */
};

/*!
 * @brief A listing shows landed bytes beside a shorter write, not after a cut
 *
 * A cut of the file's resource fork leaves them.
 *
 * @param[in] what  what follows the 200 bytes
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_beside_a_shorter_write(enum shorter_write what)
{
    static const char data[200];
    struct afp_fake_server fake;
    struct listing_call call;
    struct afp_file_info *fp = NULL;
    char path[112];
    pthread_t thread;
    int refused = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.listing_entries = LISTED_FILES;
    fake.listing_page = 30;
    fake.listing_lengths = 1;
    /* The listing's second reply waits for the test. */
    fake.hold = afpEnumerateExt2;
    fake.hold_skip = 1;
    fake.hold_aside = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    afp_fake_server_list_dir(&fake, path, sizeof(path));
    call.fake = &fake;

    if (pthread_create(&thread, NULL, list_folder, &call) != 0) {
        ret = 2;
    } else {
        /* The first reply, which holds the file's entry, is answered: the
         * file's 200 bytes land after it. */
        if (afp_fake_server_wait_held(&fake) != 0
                || ml_open(&fake.volume, path, O_WRONLY, &fp) != 0
                || ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                != (int) sizeof(data)
                || ml_fsync(&fake.volume, fp) != 0
                || (what == SHORTER_AFTER_A_CUT
                    && ml_ftruncate(&fake.volume, fp, 0) != 0)) {
            ret = 3;
        } else if (what == SHORTER_CUT_REFUSED) {
            /* The server refuses the cut, and the file keeps its length. */
            fake.refuse = afpSetForkParms;

            if (ml_ftruncate(&fake.volume, fp, 0) != -EACCES) {
                ret = 4;
            }
        } else if (what == SHORTER_RESOURCE_CUT) {
            if (ml_truncateresourcefork(&fake.volume, path, 0) != 0) {
                ret = 4;
            }
        } else {
            /* The fork's requests are refused as another session's: its
             * next 50 bytes stay held until the listing has returned. */
            if (what != SHORTER_LANDS) {
                fp->session++;
                refused = 1;
            }

            if (ml_write(&fake.volume, data, 50, 0, 0, fp) != 50
                    || (what == SHORTER_LANDS
                        && ml_fsync(&fake.volume, fp) != 0)) {
                ret = 4;
            }
        }

        if (ret == 0 && __atomic_load_n(&call.ended, __ATOMIC_ACQUIRE)) {
            ret = 5;
        }

        afp_fake_server_release(&fake);
        pthread_join(thread, NULL);

        if (ret == 0 && (call.result != 0 || call.l.count != LISTED_FILES)) {
            ret = 6;
        } else if (ret == 0 && call.l.entries[0].size
                   != (what == SHORTER_AFTER_A_CUT ? 50 : sizeof(data))) {
            /* The 200 bytes land after the listing is numbered, and a
             * truncation of their fork ends what a landing told. */
            ret = 7;
        }

        afp_listing_free(&call.l);
    }

    if (refused) {
        fp->session--;
    }

    return finish(&fake, fp, 0, 8, ret);
}

/*!
 * @brief Bytes short of a quantum wait for all their fork's writes on their way
 *
 * They leave at the last reply, with no further call.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_held_bytes_wait_for_every_write_on_its_way(void)
{
    const struct timespec settle = { 0, 50 * 1000 * 1000 };
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.hold_skip = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    keep_written(&fake);

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, pattern, 2 * QUANTUM + 100, 0, 0, fp)
               != 2 * QUANTUM + 100) {
        ret = 3;
    } else if (afp_fake_server_wait_held(&fake) != 0
               || !afp_fake_server_queued_becomes(&fake, 1)) {
        ret = 4;
    } else {
        /* Time for the first reply to bring the tender to the fork. */
        nanosleep(&settle, NULL);

        if (written_out(&fake, afpWriteExt) != 2) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !afp_fake_server_count_becomes(&fake, afpWriteExt, 3)) {
        ret = 6;
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 7;
    }

    free(fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && memcmp(received, pattern, 2 * QUANTUM + 100) != 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A fork that failed holds no request of its file back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_fork_holds_no_request_back(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct utimbuf times = { 1700000000, 1700000000 };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        if (ml_write(&fake.volume, pattern, QUANTUM, 0, 0, fp) != QUANTUM
                || afp_fake_server_wait_held(&fake) != 0
                || ml_write(&fake.volume, pattern, 100, QUANTUM, 0, fp)
                != 100) {
            ret = 3;
        }

        afp_fake_server_release(&fake);

        /* The refusal has reached the fork once nothing is unanswered. */
        if (ret == 0 && !afp_fake_server_queued_becomes(&fake, 0)) {
            ret = 4;
        } else if (ret == 0 && ml_utime(&fake.volume, "/f", &times) != 0) {
            ret = 5;
        } else if (ret == 0 && ml_fsync(&fake.volume, fp) != -ENOSPC) {
            ret = 6;
        }
    }

    if (fp != NULL && ml_close(&fake.volume, fp) != -ENOSPC && ret == 0) {
        ret = 7;
    }

    if (ret == 0 && afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 8;
    }

    free(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write that took no byte gives its file no length
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_write_gives_no_length(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_listing l;
    char path[112];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 200;
    fake.listing_lengths = 1;
    /* With a write on its way no landing ends the length the fork gives. */
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    afp_fake_server_list_dir(&fake, path, sizeof(path));

    if (ml_open(&fake.volume, path, O_WRONLY, &fp) != 0
            || ml_write(&fake.volume, pattern, QUANTUM, 0, 0, fp) != QUANTUM
            || afp_fake_server_wait_held(&fake) != 0
            || !afp_server_reconnect_try_begin(fake.server)) {
        ret = 2;
    } else {
        if (ml_write(&fake.volume, pattern, QUANTUM, 10 * QUANTUM, 0, fp)
                != -EIO) {
            ret = 3;
        }

        afp_server_reconnect_end(fake.server);

        if (ret == 0 && (ml_list_directory(&fake.volume, "/dir", &l) != 0
                         || l.count != 1)) {
            ret = 4;
        } else if (ret == 0 && l.entries[0].size != QUANTUM) {
            ret = 5;
        }

        afp_listing_free(&l);
    }

    afp_fake_server_release(&fake);
    return finish(&fake, fp, 0, 6, ret);
}

/*!
 * @brief A suspend waits for a write that is under way
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_suspend_waits_for_a_write_under_way(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct long_write call;
    struct other_suspend suspend;
    pthread_t writer;
    pthread_t sleeper;
    int asleep = 0;
    int last;
    int slept;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.hold = afpWriteExt;

    if (start(&fake, 2) != 0) {
        return 1;
    }

    keep_written(&fake);
    /* The suspend finds the volume among its server's. */
    fake.volume.attached = AFP_VOLUME_ATTACHED;
    fake.server->volumes = &fake.volume;
    fake.server->num_volumes = 1;
    call.fake = &fake;
    call.data = pattern;
    call.size = 3 * QUANTUM;
    suspend.server = fake.server;
    suspend.result = -2;

    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else {
        call.fp = fp;

        if (pthread_create(&writer, NULL, write_long, &call) != 0) {
            ret = 3;
        } else {
            if (afp_fake_server_wait_held(&fake) != 0
                    || !afp_fake_server_queued_becomes(&fake, 2)) {
                ret = 4;
            } else if (pthread_create(&sleeper, NULL, suspend_apart,
                                      &suspend) != 0) {
                ret = 5;
            } else {
                asleep = 1;

                /* The suspend marks the server, then looks at the fork. */
                for (int tries = 0; !afp_server_is_suspended(fake.server)
                        && tries < 400; tries++) {
                    nanosleep(&step, NULL);
                }

                /* A suspend that passed the fork by has its FPZzzzz out
                 * within this wait. */
                for (int waited = 0; waited <= 100
                        && afp_fake_server_queued(&fake) != 3; waited += 5) {
                    nanosleep(&step, NULL);
                }
            }

            afp_fake_server_release(&fake);

            if (asleep) {
                pthread_join(sleeper, NULL);
            }

            pthread_join(writer, NULL);
        }
    }

    last = afp_fake_server_request_of(&fake, afpWriteExt, 2);
    slept = afp_fake_server_request_of(&fake, afpZzzzz, 0);

    if (ret == 0 && (call.result != 3 * QUANTUM || suspend.result != 0)) {
        ret = 6;
    } else if (ret == 0 && (last < 0 || slept < last)) {
        ret = 7;
    }

    fake.server->volumes = NULL;
    fake.server->num_volumes = 0;

    /* The close fails on the session that sleeps. */
    if (fp != NULL) {
        ml_close(&fake.volume, fp);
    }

    free(fp);
    afp_fake_server_stop(&fake);

    if (ret == 0 && memcmp(received, pattern, 3 * QUANTUM) != 0) {
        ret = 8;
    }

    return ret;
}

/*! A detach made on a thread of its own */
struct other_detach {
    struct afp_volume *volume;
    int result;
};

/*!
 * @brief Detach a volume, as an unmount does on another thread
 *
 * @param[in,out] arg  the detach, whose result receives the call's
 * @returns NULL
 */
static void *detach_apart(void *arg)
{
    struct other_detach *o = arg;
    o->result = afp_detach_volume(o->volume);
    return NULL;
}

/*! An exit's send made on a thread of its own */
struct other_exit {
    struct afp_fake_server *fake;
    int result;
    unsigned int closed; /*!< the closes the server had when it returned */
    int done;            /*!< whether it returned; read atomically */
};

/*!
 * @brief Send what a server's open files hold, as an exit does
 *
 * @param[in,out] arg  the send, whose result receives the call's
 * @returns NULL
 */
static void *exit_apart(void *arg)
{
    struct other_exit *o = arg;
    o->result = afp_server_send_held(o->fake->server);
    o->closed = afp_fake_server_count(o->fake, afpCloseFork);
    __atomic_store_n(&o->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief An exit waits for a detach that is under way
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_exit_waits_for_a_detach_under_way(void)
{
    static const char data[QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct other_detach detach;
    struct other_exit exiting;
    pthread_t detacher;
    pthread_t sender;
    int sending = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&exiting, 0, sizeof(exiting));
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    /* The detach and the send find the volume among its server's. */
    fake.volume.attached = AFP_VOLUME_ATTACHED;
    fake.server->volumes = &fake.volume;
    fake.server->num_volumes = 1;
    detach.volume = &fake.volume;
    detach.result = -2;
    exiting.fake = &fake;
    exiting.result = -2;

    /* The fork holds 100 bytes behind a write whose answer is held. */
    if (ml_open(&fake.volume, "/f", O_WRONLY, &fp) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data)
               || afp_fake_server_wait_held(&fake) != 0
               || ml_write(&fake.volume, data, 100, QUANTUM, 0, fp) != 100
               || written_out(&fake, afpWriteExt) != 1) {
        ret = 3;
    } else if (pthread_create(&detacher, NULL, detach_apart, &detach) != 0) {
        ret = 4;
    } else {
        /* The detach sends the held bytes, then waits for both writes. */
        if (!afp_fake_server_queued_becomes(&fake, 2)) {
            ret = 5;
        } else if (pthread_create(&sender, NULL, exit_apart, &exiting) != 0) {
            ret = 6;
        } else {
            sending = 1;
        }

        /* A send that returns while the detach waits did not wait for it. */
        for (int waited = 0; ret == 0 && waited < 100; waited += 5) {
            if (__atomic_load_n(&exiting.done, __ATOMIC_ACQUIRE)) {
                ret = 7;
            }

            nanosleep(&step, NULL);
        }

        afp_fake_server_release(&fake);
        pthread_join(detacher, NULL);

        if (sending) {
            pthread_join(sender, NULL);
        }

        /* The detach freed the fork's record. */
        fp = NULL;

        if (ret == 0 && (detach.result != 0 || exiting.result != 0
                         || exiting.closed != 1)) {
            ret = 8;
        }
    }

    fake.server->volumes = NULL;
    fake.server->num_volumes = 0;
    afp_fake_server_release(&fake);
    return finish(&fake, fp, 0, 9, ret);
}

#if defined(O_DIRECT) || defined(O_DSYNC)
/*!
 * @brief A write through a fork opened with the flag waits for the server
 *
 * @param[in] flag  O_DIRECT or O_DSYNC
 * @returns 0, or the number of the step that failed
 */
static int utest_flagged_writes_wait_for_the_server(int flag)
{
    struct afp_fake_server fake;
    struct write_call call;
    pthread_t writer;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&call, 0, sizeof(call));
    fake.hold = afpWriteExt;

    if (start(&fake, 4) != 0) {
        return 1;
    }

    call.fake = &fake;
    call.count = 1;

    if (ml_open(&fake.volume, "/f", O_WRONLY | flag, &call.fp) != 0) {
        ret = 2;
    } else if (pthread_create(&writer, NULL, write_quanta, &call) != 0) {
        ret = 3;
    } else {
        if (afp_fake_server_wait_held(&fake) != 0) {
            ret = 4;
        }

        /* A write that returns while the answer is held did not wait for it. */
        for (int waited = 0; ret == 0 && waited < 100; waited += 5) {
            if (__atomic_load_n(&call.done, __ATOMIC_ACQUIRE)) {
                ret = 5;
            }

            nanosleep(&step, NULL);
        }

        afp_fake_server_release(&fake);
        pthread_join(writer, NULL);

        if (ret == 0 && (call.result != 0
                         || afp_fake_server_count(&fake, afpWriteExt) != 1)) {
            ret = 6;
        }
    }

    return finish(&fake, call.fp, 0, 7, ret);
}
#endif

/*!
 * @brief Run the checks of the writes on a volume with a window as TAP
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
    TEST_int(utest_small_writes_join_into_a_quantum(), 0,
             "bytes that follow a write on its way go out as one request of "
             "a quantum, and what is left when its reply comes");
    TEST_int(utest_bytes_leave_at_once_with_none_on_their_way(), 0,
             "bytes short of a quantum leave at once when no write of their "
             "fork is on its way, and their reply ends the length they gave "
             "the file");
    TEST_int(utest_held_bytes_wait_for_no_other_reply(), 0,
             "no fork's bytes wait for another fork's reply");
    TEST_int(utest_a_write_without_room_waits(0), 0,
             "a fork keeps no more than the window of writes on their way");
    TEST_int(utest_the_most_writes_are_kept_on_their_way(), 0,
             "a volume set to the most writes keeps that many on their way");
    TEST_int(utest_each_count_starts_its_own(), 0,
             "a volume's reads ahead and writes behind start by their own "
             "counts");
    TEST_int(utest_unanswered_writes_fail_after_one_wait(), 0,
             "a fork whose writes go unanswered fails its flush after one "
             "wait");
    TEST_int(utest_a_stat_behind_unanswered_writes_fails_with_them(0), 0,
             "a stat behind writes the server leaves unanswered fails with "
             "them");
    TEST_int(utest_a_stat_behind_unanswered_writes_fails_with_them(1), 0,
             "a stat after the time of unanswered writes asks the server");
    TEST_int(utest_a_stat_behind_unanswered_writes_fails_with_them(2), 0,
             "a change of a file's time behind unanswered writes is not "
             "sent");
    TEST_int(utest_a_stat_behind_unanswered_writes_fails_with_them(3), 0,
             "a suspend behind unanswered writes asks the server to sleep "
             "all the same");
    TEST_int(utest_a_stat_behind_unanswered_writes_fails_with_them(4), 0,
             "a stat behind held bytes fails with the write they wait for");
    TEST_int(utest_a_stat_behind_unanswered_writes_fails_with_them(5), 0,
             "a stat fails with the held bytes its own drain sends");
    TEST_int(utest_a_renewed_deadline_fails_no_later_call(), 0,
             "a reply beside a wait that ran out fails no call that begins "
             "after it");
    TEST_int(utest_a_stat_that_waits_for_a_writer_fails_with_it(), 0,
             "a stat that waits for a fork's writer fails with it");
    TEST_int(utest_a_write_without_room_waits(1), 0,
             "a write over bytes on their way waits for their reply");
    TEST_int(utest_failure_stays_with_the_fork(), 0,
             "a refused write fails the fork's flush, later writes and close, "
             "and the log names its file once");
    TEST_int(utest_a_failed_fork_holds_no_request_back(), 0,
             "a fork that failed holds no request of its file back");
    TEST_int(utest_held_bytes_wait_for_every_write_on_its_way(), 0,
             "bytes short of a quantum wait for every write of their fork "
             "on its way");
    TEST_int(utest_two_forks_write_in_order(0, "/f"), 0,
             "a write through a second fork lands after the first fork's");
    TEST_int(utest_two_forks_write_in_order(1, "/f"), 0,
             "an append through a second fork lands after the first fork's");
    TEST_int(utest_two_forks_write_in_order(0, "/F"), 0,
             "a write through another spelling of the name lands after the "
             "first fork's");
    TEST_int(utest_a_closed_fork_is_refused_beside_an_open_one(), 0,
             "the server refuses a closed fork's number beside an open fork");
    TEST_int(utest_held_bytes_land_first(afpReadExt), 0,
             "a read through another fork follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpSetForkParms), 0,
             "an open that truncates follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpSetFileDirParms), 0,
             "a change of the file's time follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpSetFileParms), 0,
             "a write of the Finder information follows the bytes a fork "
             "holds");
    TEST_int(utest_held_bytes_land_first(afpGetFileDirParms), 0,
             "a stat of the file follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpMoveAndRename), 0,
             "a rename of the file follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpExchangeFiles), 0,
             "an exchange of the file follows the bytes a fork holds");
    TEST_int(utest_finder_information_follows_a_fork_of_another_spelling(), 0,
             "a write of the Finder information under another spelling of "
             "the name follows the bytes a fork holds");
    TEST_int(utest_finder_information_handle_follows_another_spelling(), 0,
             "a Finder information handle written once its name left the "
             "cache follows the bytes a fork of another spelling holds");
    TEST_int(utest_a_server_copy_follows_held_bytes(), 0,
             "a copy on the server follows the bytes its source's fork "
             "holds");
    TEST_int(utest_unmount_sends_before_it_closes(), 0,
             "an unmount sends what a fork holds before it closes the fork");
    TEST_int(utest_a_handle_without_a_fork_fails_at_once(), 0,
             "a handle without a fork fails a write at once");
    TEST_int(utest_a_write_on_a_sleeping_session_fails(), 0,
             "a write on a session that sleeps fails, and the fork stays "
             "usable");
    TEST_int(utest_held_bytes_outlast_a_reconnect(), 0,
             "bytes whose request cannot leave stay held, and go out once "
             "the session takes requests again");
    TEST_int(utest_a_close_kept_beside_a_reconnect_leaves_at_a_reply(), 0,
             "a close kept beside a reconnect that changed nothing leaves "
             "once the server answers again");
    TEST_int(utest_a_request_given_up_frees_its_place_for_held_bytes(), 0,
             "bytes a full replay cache kept from the tender leave once its "
             "own request is given up");
    TEST_int(utest_a_quantum_that_cannot_leave_fails_its_write(), 0,
             "a quantum whose request cannot leave fails its write alone");
    TEST_int(utest_a_failed_write_leaves_none_of_its_bytes(), 0,
             "a write that fails once it has filled the held bytes to a "
             "quantum leaves none of its bytes held");
    TEST_int(utest_a_failed_write_gives_no_length(), 0,
             "a write that took no byte gives its file no length");
    TEST_int(utest_no_request_overtakes_bytes_that_cannot_leave(), 0,
             "no request overtakes a file's bytes that cannot leave");
    TEST_int(utest_a_session_going_to_sleep_writes_through(), 0,
             "a session marked for its sleep takes a write itself");
    TEST_int(utest_a_suspend_sends_what_files_hold(), 0,
             "a suspend sends what the open files hold before the session "
             "sleeps");
    TEST_int(utest_a_suspend_sleeps_beside_a_failed_file(), 0,
             "a suspend sleeps beside a file whose write the server refused");
    TEST_int(utest_bytes_that_may_leave_end_with_a_failure(), 0,
             "a volume has bytes that may leave until their fork fails");
    TEST_int(utest_a_suspend_waits_for_a_write_under_way(), 0,
             "a suspend waits for a write that is under way");
    TEST_int(utest_an_exit_waits_for_a_detach_under_way(), 0,
             "an exit waits for a detach that is under way");
    TEST_int(utest_a_suspend_of_a_sleeping_session_keeps_its_mark(), 0,
             "a suspend of a session that sleeps fails and leaves its mark");
    TEST_int(utest_a_suspend_beside_another_fails_at_once(), 0,
             "a suspend beside one on its way fails at once and sends "
             "nothing");
    TEST_int(utest_a_shutdown_notice_sends_each_file_once(), 0,
             "a shutdown notice sends what each file holds, once");
    TEST_int(utest_a_waiting_writer_holds_no_other_fork(), 0,
             "a writer that waits for a reply holds no other fork's bytes");
    TEST_int(utest_a_write_dropped_for_its_id_tells_its_fork(), 0,
             "a write dropped for its request ID is taken off with no call");
    TEST_int(utest_the_tender_waits_for_no_reply(), 0,
             "the tender takes a reply and waits for none");
    TEST_int(utest_a_write_elsewhere_sends_held_bytes_first(), 0,
             "a write that does not continue held bytes sends them first");
    TEST_int(utest_a_full_replay_cache_fails_no_write(), 0,
             "a full replay cache fails no write");
    TEST_int(utest_a_refused_write_waits_for_its_reply(), 0,
             "a write a full replay cache refuses goes out as a request its "
             "writer waits for");
    TEST_int(utest_writes_under_a_larger_quantum(0), 0,
             "writes short of a mebibyte join into a request of the "
             "server's quantum");
    TEST_int(utest_writes_under_a_larger_quantum(1), 0,
             "a write of a mebibyte leaves as it came where the quantum is "
             "larger");
    TEST_int(utest_a_bursts_last_bytes_leave_with_no_call(200, 2, 10), 0,
             "the last bytes of a burst reach the server with no further "
             "call");
    TEST_int(utest_bytes_a_close_cannot_send_go_with_the_fork(), 0,
             "the bytes a close cannot send go with the fork, and none of "
             "them leaves afterwards");
    TEST_int(utest_a_short_write_is_a_full_volume(), 0,
             "a write the server takes short fails the fork for want of "
             "space");
    TEST_int(utest_a_refusal_gives_no_reply_up(), 0,
             "a refused write leaves the later writes' replies to be read");
    TEST_int(utest_a_stat_shows_every_returned_write(), 0,
             "no stat shows less than a write that had returned before it");
    TEST_int(utest_a_listing_shows_every_returned_write(), 0,
             "no listing shows a file shorter than a write that had "
             "returned before it");
    TEST_int(utest_a_listing_beside_a_close(0), 0,
             "no listing gives a file closed meanwhile a length from before "
             "its last write");
    TEST_int(utest_a_listing_beside_a_close(1), 0,
             "a listing asks the server again about no file but one that "
             "changed");
    TEST_int(utest_a_bursts_last_bytes_leave_with_no_call(40, 1,
                                                          1048576 - 4096), 0,
             "a reply that comes while its fork's writer is in a call is "
             "taken afterwards");
    TEST_int(utest_a_listing_shows_held_bytes(0), 0,
             "a listing shows the bytes a fork holds");
    TEST_int(utest_a_listing_shows_held_bytes(1), 0,
             "a listing shows the bytes held by a fork of another spelling "
             "of the file's name");
    TEST_int(utest_a_stat_shows_held_bytes("/f", 0), 0,
             "a stat shows the bytes a fork holds that cannot leave");
    TEST_int(utest_a_stat_shows_held_bytes("/F", 0), 0,
             "a stat of another spelling of a fork's name shows the bytes "
             "the fork holds");
    TEST_int(utest_a_stat_shows_held_bytes("/f", 1), 0,
             "a stat of another file at a fork's name shows none of the "
             "fork's bytes");
    TEST_int(utest_a_failed_fork_gives_its_file_no_length(), 0,
             "a fork that failed gives its file no length");
    TEST_int(utest_a_listing_shows_bytes_landed_meanwhile(), 0,
             "a listing asked for before a fork's bytes landed shows them");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_HELD), 0,
             "a listing asked for before a fork's bytes landed shows them "
             "beside bytes held since that reach less far");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_LANDS), 0,
             "a listing asked for before a fork's bytes landed shows them "
             "beside bytes that landed since and reach less far");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_AFTER_A_CUT), 0,
             "a listing asked for before a fork's bytes landed shows none "
             "of them once the mount has cut the file");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_CUT_REFUSED), 0,
             "a listing asked for before a fork's bytes landed shows them "
             "after a truncation the server refused");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_RESOURCE_CUT), 0,
             "a listing asked for before a fork's bytes landed shows them "
             "after a truncation of the file's resource fork");
#ifdef O_DIRECT
    TEST_int(utest_flagged_writes_wait_for_the_server(O_DIRECT), 0,
             "a write through a fork opened with O_DIRECT waits for the "
             "server");
#endif
#ifdef O_DSYNC
    TEST_int(utest_flagged_writes_wait_for_the_server(O_DSYNC), 0,
             "a write through a fork opened with O_DSYNC waits for the "
             "server");
#endif
    return test_tap_finish();
}
