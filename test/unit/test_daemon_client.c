/*
 *  test_daemon_client.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of afpsld's answers to its clients, each sent through a
 *        sendmsg() of the test's that takes what a case gives it
 */

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>

#include "lib/afp_internal.h"

#include "daemon/commands.h"
#include "daemon/daemon_client.h"
#include "daemon/stateless_ipc.h"
#include "tap.h"

static const char payload[] = "the answer's bytes";
static const char log_text[] = "a line of the command's log\n";

/* What each call of sendmsg() takes: bytes, 0 for all it is given, or -1 for
 * a signal before any; the calls past the last take all */
static ssize_t takes[8];
static unsigned int calls;
static unsigned char wire[1024];
static size_t wire_len;
static const void *answer_bytes;
static int given_in_place;

/*!
 * @brief Take what the case gives this call of the iovecs' bytes
 *
 * @param[in] fd     unused
 * @param[in] msg    the bytes offered
 * @param[in] flags  unused
 * @returns the bytes taken, or -1 with EINTR
 */
ssize_t sendmsg(int fd, const struct msghdr *msg, int flags)
{
    ssize_t take = calls < sizeof(takes) / sizeof(takes[0]) ? takes[calls]
                   : 0;
    size_t taken = 0;
    (void) fd;
    (void) flags;
    calls++;

    for (size_t i = 0; calls == 1 && i < (size_t) msg->msg_iovlen; i++) { //NOSONAR c:S1905: msg_iovlen is an int on FreeBSD, NetBSD, macOS and illumos
        if ((const void *) msg->msg_iov[i].iov_base == answer_bytes) {
            given_in_place = 1;
        }
    }

    if (take < 0) {
        errno = EINTR;
        return -1;
    }

    for (size_t i = 0; i < (size_t) msg->msg_iovlen; i++) { //NOSONAR c:S1905: msg_iovlen is an int on FreeBSD, NetBSD, macOS and illumos
        size_t n = msg->msg_iov[i].iov_len;

        if (take > 0 && n > (size_t) take - taken) {
            n = (size_t) take - taken;
        }

        if (n > sizeof(wire) - wire_len) {
            n = sizeof(wire) - wire_len;
        }

        memcpy(wire + wire_len, msg->msg_iov[i].iov_base, n);
        wire_len += n;
        taken += n;
    }

    return (ssize_t) taken;
}

/*!
 * @brief Run no command: the tests send answers alone
 *
 * @param[in] c  unused
 * @returns 0
 */
int process_command(struct daemon_client *c)
{
    (void) c;
    return 0;
}

/*!
 * @brief Send an answer, each call of sendmsg() taking what the case gives,
 *        and compare the bytes sent with the frame the client reads
 *
 * @param[in] script  what each call takes, ended by a 0
 * @param[in] want    the calls the send makes
 * @returns 0, or the number of the step that failed
 */
static int answer_sent(const ssize_t *script, unsigned int want)
{
    static struct daemon_client c;
    struct afpsl_ipc_response_header header = { .result = 7, .len = 0 };
    struct afpsl_ipc_response_header sent;
    struct afpsl_ipc_log_footer footer;
    unsigned char answer[sizeof(header) + sizeof(payload)];
    unsigned char before[sizeof(answer)];
    size_t at;
    int ret = 0;
    memset(&c, 0, sizeof(c));
    pthread_mutex_init(&c.command_string_mutex, NULL);
    memcpy(c.outgoing_string, log_text, sizeof(log_text) - 1);
    c.outgoing_string_len = sizeof(log_text) - 1;
    memcpy(answer, &header, sizeof(header));
    memcpy(answer + sizeof(header), payload, sizeof(payload));
    memcpy(before, answer, sizeof(answer));
    memset(takes, 0, sizeof(takes));

    for (unsigned int i = 0; script[i] != 0; i++) {
        takes[i] = script[i];
    }

    calls = 0;
    wire_len = 0;
    answer_bytes = answer + sizeof(header);
    given_in_place = 0;

    if (send_command(&c, sizeof(answer), (const char *) answer) != 0) {
        ret = 1;
    } else if (calls != want) {
        ret = 2;
    } else if (wire_len != sizeof(answer) + c.outgoing_string_len
               + sizeof(footer)) {
        ret = 3;
    } else {
        memcpy(&sent, wire, sizeof(sent));
        at = sizeof(header);

        if (sent.result != header.result || sent.len != wire_len) {
            ret = 4;
        } else if (memcmp(wire + at, payload, sizeof(payload)) != 0) {
            ret = 5;
        } else if (memcmp(wire + at + sizeof(payload), log_text,
                          sizeof(log_text) - 1) != 0) {
            ret = 6;
        } else {
            memcpy(&footer, wire + wire_len - sizeof(footer), sizeof(footer));
            ret = footer.magic == AFPSL_IPC_LOG_MAGIC
                  && footer.log_len == sizeof(log_text) - 1 ? 0 : 7;
        }
    }

    if (ret == 0 && memcmp(answer, before, sizeof(answer)) != 0) {
        ret = 8;
    } else if (ret == 0 && !given_in_place) {
        ret = 9;
    }

    pthread_mutex_destroy(&c.command_string_mutex);
    return ret;
}

/*!
 * @brief Run afpsld's answer checks as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    static const ssize_t whole[] = { 0 };
    /* A part of the header, then into the payload, then into the log text */
    static const ssize_t short_returns[] = { 3, 9, 30, 0 };
    static const ssize_t interrupted[] = { -1, 5, -1, 0 };
    test_tap_init(argc, argv);
    TEST_int(answer_sent(whole, 1), 0,
             "an answer goes in one call: its header with the frame's length, "
             "its bytes from the caller's buffer, the log text and the footer");
    TEST_int(answer_sent(short_returns, 4), 0,
             "a send cut short goes on from the byte where it stopped, across "
             "the header, the answer and the log text");
    TEST_int(answer_sent(interrupted, 4), 0,
             "a signal before a call's first byte sends it again");
    return test_tap_finish();
}
