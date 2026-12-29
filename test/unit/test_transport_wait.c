/*
 * test_transport_wait.c: a raw command waits as its timeout says
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit test of a raw command's wait against the fake AFP server
 */

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <netatalk-client/transport.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/dsi.h"
#include "lib/dsi_protocol.h"
#include "login_password.h"
#include "ring_helpers.h"
#include "tap.h"

/* The sends that woke the loop */
static unsigned int wakes;

struct raw_in_thread {
    struct afpc_transport *transport;
    unsigned char command;
    int timeout;
    int afp_result;
    int result;
    long waited_ms;
};

/*!
 * @brief Drop a log line of the transport
 *
 * @param[in] context   unused
 * @param[in] loglevel  unused
 * @param[in] message   unused
 */
static void discard_log(void *context, int loglevel, const char *message)
{
    (void)context;
    (void)loglevel;
    (void)message;
}

/*!
 * @brief Count the sends that wake the loop
 *
 * @param[in] point   the point reached
 * @param[in] object  unused
 * @returns 0
 */
static int count_wakes(enum afpc_point point, void *object)
{
    (void)object;

    if (point == AFPC_POINT_SEND_WAKE) {
        __atomic_add_fetch(&wakes, 1, __ATOMIC_RELAXED);
    }

    return 0;
}

/*!
 * @brief The sends that have woken the loop so far
 *
 * @returns their count
 */
static unsigned int wake_count(void)
{
    return __atomic_load_n(&wakes, __ATOMIC_RELAXED);
}

/*!
 * @brief Send an AFP payload as a raw command, timing the call
 *
 * @param[in,out] r            the raw_in_thread, which gives the timeout and
 *                             takes the results and the call's milliseconds
 * @param[in]     payload      the AFP request, its command byte first
 * @param[in]     size         bytes of payload
 * @param[in]     dsi_command  AFPC_DSI_COMMAND or AFPC_DSI_WRITE
 */
static void send_payload(struct raw_in_thread *r, const void *payload,
                         size_t size, unsigned char dsi_command)
{
    unsigned char reply[64];
    struct timespec start;
    struct timespec end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    r->result = afpc_transport_raw_command(r->transport, payload, size,
                                           dsi_command, 0, r->timeout,
                                           &r->afp_result, reply,
                                           sizeof(reply), NULL);
    clock_gettime(CLOCK_MONOTONIC, &end);
    r->waited_ms = (long)(end.tv_sec - start.tv_sec) * 1000L
                   + (end.tv_nsec - start.tv_nsec) / 1000000L;
}

/*!
 * @brief Send a raw AFP command with no parameters, on a thread of its own
 *
 * @param[in,out] arg  the raw_in_thread, which gives the command and takes
 *                     the results and the call's milliseconds
 * @returns NULL
 */
static void *send_raw(void *arg)
{
    struct raw_in_thread *r = arg;
    const unsigned char payload[2] = { r->command, 0 };
    send_payload(r, payload, sizeof(payload), AFPC_DSI_COMMAND);
    return NULL;
}

/*!
 * @brief Hold the server's answer to the next request of a command
 *
 * @param[in,out] fake     the fake server
 * @param[in]     command  the AFP command
 */
static void hold_next(struct afp_fake_server *fake, unsigned char command)
{
    pthread_mutex_lock(&fake->hold_mutex);
    fake->hold = command;
    fake->held = 0;
    fake->released = 0;
    pthread_mutex_unlock(&fake->hold_mutex);
}

/*!
 * @brief Check a raw command's wait against the fake AFP server
 *
 * @param[in] argc  argument count
 * @param[in] argv  --tap for TAP output
 * @returns EXIT_SUCCESS, or EXIT_FAILURE at the first failed check
 */
int main(int argc, char **argv)
{
    static const struct {
        unsigned char command;
        int timeout;
        int wait;
    } timeouts[] = {
        { afpGetSrvrParms, -1, DSI_NO_LIMIT },
        { afpGetSrvrParms, 0, 120 },
        { afpGetSrvrParms, 70000, 65535 },
        { afpGetSrvrParms, 300, 300 },
        { afpCopyFile, 0, 120 },
    };
    /* An FPWrite far longer than the socket buffers the test sets. */
    static unsigned char long_write[4U * 1024U * 1024U];
    const unsigned char payload[2] = { afpGetSrvrParms, 0 };
    const int small = 4096;
    unsigned char reply[64];
    struct afpc_transport_options options;
    struct afpc_transport *transport = NULL;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct raw_in_thread r;
    pthread_t sender;
    unsigned int accepted;
    int afp_result;
    test_tap_init(argc, argv);
    signal(SIGPIPE, SIG_IGN);
    CHECK(afpc_transport_init(discard_log, NULL) == 0);
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;
    CHECK(afp_fake_server_listen(&fake) == 0);
    memset(&options, 0, sizeof(options));
    options.host = "127.0.0.1";
    options.port = ntohs(fake.listen_addr.sin_port);
    options.uam_mask = AFPC_UAM_NO_USER_AUTH;
    CHECK(afpc_transport_connect(&options, &transport) == 0);
    server = get_server_base();
    CHECK(server != NULL && server->next == NULL);
    r.transport = transport;
    afpc_set_test_point(count_wakes);

    /* A raw command's slot takes its timeout, a copy's too; the no-limit
     * answer comes 2 s on, past the 1 s timeout of the next case. */
    for (size_t i = 0; i < sizeof(timeouts) / sizeof(timeouts[0]); i++) {
        hold_next(&fake, timeouts[i].command);
        r.command = timeouts[i].command;
        r.timeout = timeouts[i].timeout;
        r.afp_result = 1;
        r.result = 1;
        CHECK(pthread_create(&sender, NULL, send_raw, &r) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(ring_lead_wait(server) == timeouts[i].wait);

        if (i == 0) {
            sleep(2);
        }

        afp_fake_server_release(&fake);
        pthread_join(sender, NULL);
        CHECK(r.result == 0 && r.afp_result == 0);
    }

    /* Each wait above is longer than the connected loop's tickle. */
    CHECK(wake_count() == 0);
    hold_next(&fake, afpGetSrvrParms);
    r.command = afpGetSrvrParms;
    r.timeout = 1;
    r.afp_result = 1;
    r.result = 1;
    CHECK(pthread_create(&sender, NULL, send_raw, &r) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    pthread_join(sender, NULL);
    CHECK(r.result == -ETIMEDOUT);
    /* A tenth of the second is the two clocks' allowance. */
    CHECK(r.waited_ms >= 900 && r.waited_ms < 20000);
    CHECK(wake_count() == 1);
    CHECK(ring_ended_current(server));
    ring_await_disconnected(server);
    CHECK(__atomic_load_n(&server->fd, __ATOMIC_ACQUIRE) < 0);
    afp_fake_server_release(&fake);
    /* A guest session reconnects: it needs no password. */
    fake.hold = 0;
    r.timeout = 0;
    r.afp_result = 1;
    r.result = 1;
    send_raw(&r);
    CHECK(r.result == 0 && r.afp_result == 0);
    CHECK(__atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
          == SERVER_STATE_CONNECTED);
    /* A wait of DSI_TICKLE_WAIT itself wakes the loop; the default does not. */
    __atomic_store_n(&wakes, 0, __ATOMIC_RELAXED);
    send_raw(&r);
    CHECK(r.result == 0 && r.afp_result == 0 && wake_count() == 0);
    r.timeout = DSI_TICKLE_WAIT;
    send_raw(&r);
    CHECK(r.result == 0 && r.afp_result == 0 && wake_count() == 1);
    /* The fake reads no further than a header while the test holds its lock. */
    pthread_mutex_lock(&fake.lock);
    CHECK(setsockopt(afpc_transport_socket(transport), SOL_SOCKET, SO_SNDBUF,
                     &small, sizeof(small)) == 0);
    CHECK(setsockopt(fake.connections[fake.accepted - 1], SOL_SOCKET,
                     SO_RCVBUF, &small, sizeof(small)) == 0);
    r.timeout = 1;
    r.afp_result = 1;
    r.result = 1;
    long_write[0] = afpWrite;
    send_payload(&r, long_write, sizeof(long_write), AFPC_DSI_WRITE);
    pthread_mutex_unlock(&fake.lock);
    CHECK(r.result == -EIO && r.afp_result == -EIO);
    CHECK(r.waited_ms >= 900 && r.waited_ms < 20000);
    CHECK(ring_ended_current(server));
    ring_await_disconnected(server);
    r.timeout = 0;
    r.afp_result = 1;
    r.result = 1;
    send_raw(&r);
    CHECK(r.result == 0 && r.afp_result == 0);
    /* Only DSICommand and DSIWrite frame a raw command: others are refused. */
    afp_result = 1;
    CHECK(afpc_transport_raw_command(transport, payload, sizeof(payload),
                                     DSI_DSIOpenSession, 0, 0, &afp_result,
                                     reply, sizeof(reply), NULL) == -EINVAL
          && afp_result == 0);
    CHECK(afpc_transport_raw_command(transport, payload, sizeof(payload),
                                     DSI_DSITickle, 0, 0, &afp_result,
                                     reply, sizeof(reply), NULL) == -EINVAL);
    CHECK(ring_lead_wait(server) == -1);
    afpc_transport_close(&transport);
    /* The connect wiped the session's password: it cannot connect again. */
    options.username = "user";
    options.password = login_password();
    options.uam_mask = AFPC_UAM_CLEARTEXT;
    CHECK(afpc_transport_connect(&options, &transport) == 0);
    server = get_server_base();
    CHECK(server != NULL && server->next == NULL);
    loop_disconnect(server);
    accepted = fake.accepted;
    r.transport = transport;
    r.timeout = 0;
    r.afp_result = 1;
    r.result = 1;
    send_raw(&r);
    CHECK(fake.accepted == accepted);
    CHECK(r.result == -EIO && r.afp_result == -EIO);
    CHECK(afpc_transport_get_server_parameters(transport) == -EIO);
    afpc_transport_close(&transport);
    afp_fake_server_stop_listening(&fake);
    return test_tap_finish();
}
