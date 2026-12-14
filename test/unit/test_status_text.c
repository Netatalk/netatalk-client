/*
    test_status_text.c: the status text of a server

    Copyright (C) 2026 Andy Lemin (andylemin)

    This program can be distributed under the terms of the GNU GPL.
    See the file COPYING.
*/

/*!
 * @file
 * @brief Unit tests of a server's status text
 */

#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "afp_fake_server.h"
#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/dsi.h"
#include "lib/midlevel.h"
#include "ring_helpers.h"
#include "tap.h"

static struct afp_versions afp34 = { "AFP3.4", 34 };

/* The deferred sender's makes' answer, set on the making thread */
static int sender_failure;

/*!
 * @brief The program's test points: a deferred sender's make answers the
 *        case's failure
 *
 * @param[in] point   the point reached
 * @param[in] object  unused
 * @returns the failure at the make, else 0
 */
static int test_points(enum afpc_point point, void *object)
{
    (void) object;
    return point == AFPC_POINT_SENDER_MAKE ? sender_failure : 0;
}

/*!
 * @brief Swallow a log line of the library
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
 * @brief Set up a server known by its name and nothing else yet
 *
 * Its ring is made, as the status text reads it.
 *
 * @param[out] server  receives the server
 */
static void server_named(struct afp_server *server)
{
    memset(server, 0, sizeof(*server));
    afpc_dsi_ring_init(server);
    snprintf(server->server_name_printable,
             sizeof(server->server_name_printable), "Netatalk File Server");
}

/*!
 * @brief Make the loopback address at port 548 in the caller's storage
 *
 * @param[out] ai   receives the address
 * @param[out] sin  the storage it points at
 */
static void loopback_548(struct addrinfo *ai, struct sockaddr_in *sin)
{
    memset(sin, 0, sizeof(*sin));
    memset(ai, 0, sizeof(*ai));
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin->sin_port = htons(548);
    ai->ai_family = AF_INET;
    ai->ai_addr = (struct sockaddr *) sin;
    ai->ai_addrlen = sizeof(*sin);
    ai->ai_protocol = IPPROTO_TCP;
}

/*!
 * @brief Set up a server connected to the loopback address with AFP 3.4
 *
 * @param[out] server  receives the server
 * @param[out] ai      receives its address
 * @param[out] sin     the storage the address points at
 */
static void server_connected(struct afp_server *server, struct addrinfo *ai,
                             struct sockaddr_in *sin)
{
    server_named(server);
    loopback_548(ai, sin);
    snprintf(server->loginmesg, sizeof(server->loginmesg), "Welcome");
    snprintf(server->machine_type, sizeof(server->machine_type),
             "Netatalk4.6.1");
    server->used_address = ai;
    server->using_version = &afp34;
    server->connect_state = SERVER_STATE_CONNECTED;
}

/*!
 * @brief The status text ends within a 96-byte buffer
 *
 * It takes at most 95 bytes and the terminator, and nothing lands past it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_text_ends_within_its_buffer(void)
{
    struct afp_server server;
    struct addrinfo ai;
    struct sockaddr_in sin;
    char text[96 + 256];
    int len = 96;
    int pos;
    server_connected(&server, &ai, &sin);
    memset(text, 'C', sizeof(text));
    pos = afp_status_server(&server, text, &len);

    if (pos < 0 || pos >= 96) {
        return 1;
    }

    if (len != 96 - pos) {
        return 2;
    }

    if (text[95] != '\0') {
        return 3;
    }

    for (size_t i = 96; i < sizeof(text); i++) {
        if (text[i] != 'C') {
            return 4;
        }
    }

    return 0;
}

/*!
 * @brief The connection line names the address's port
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_text_names_the_port(void)
{
    struct afp_server server;
    struct addrinfo ai;
    struct sockaddr_in sin;
    char text[512];
    int len = sizeof(text);
    server_connected(&server, &ai, &sin);

    if (afp_status_server(&server, text, &len) < 0) {
        return 1;
    }

    return strstr(text, "127.0.0.1:548 (active)") != NULL ? 0 : 2;
}

/*!
 * @brief A server on its first connect reads as connecting
 *
 * Until its DSI session opens, it has an address in use but no version.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_connecting_server_names_its_state(void)
{
    struct afp_server connecting;
    struct addrinfo ai;
    struct sockaddr_in sin;
    char text[256];
    int len = sizeof(text);
    server_named(&connecting);
    loopback_548(&ai, &sin);
    connecting.used_address = &ai;
    connecting.connect_state = SERVER_STATE_CONNECTING;

    if (afp_status_server(&connecting, text, &len) <= 0) {
        return 1;
    }

    return strstr(text, "(connecting)") != NULL ? 0 : 2;
}

/*!
 * @brief A server whose session is opening again reads as connecting
 *
 * A connecting server is named by its name and state alone, as a first
 * connect's login writes the message and the rest while it connects; the
 * message of an earlier session is left out with them.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reopening_server_names_its_state(void)
{
    struct afp_server reopening;
    struct addrinfo ai;
    struct sockaddr_in sin;
    char text[1024];
    int len = sizeof(text);
    server_connected(&reopening, &ai, &sin);
    reopening.connect_state = SERVER_STATE_CONNECTING;

    if (afp_status_server(&reopening, text, &len) <= 0) {
        return 1;
    }

    if (strstr(text, "(connecting)") == NULL) {
        return 2;
    }

    return strstr(text, "Welcome") == NULL ? 0 : 3;
}

/*!
 * @brief A server whose status read failed reads as disconnected
 *
 * It has an address and no version.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_failed_server_reads_disconnected(void)
{
    struct afp_server failed;
    struct addrinfo ai;
    struct sockaddr_in sin;
    char text[256];
    int len = sizeof(text);
    server_named(&failed);
    loopback_548(&ai, &sin);
    failed.used_address = &ai;
    failed.connect_state = SERVER_STATE_DISCONNECTED;

    if (afp_status_server(&failed, text, &len) <= 0) {
        return 1;
    }

    return strstr(text, "(disconnected)") != NULL ? 0 : 2;
}

/*!
 * @brief A connected server with no address reads as active
 *
 * A replacement cleared its address as another thread's reconnect ran, so it
 * has a version and no address.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_server_without_address_reads_active(void)
{
    struct afp_server active;
    char text[256];
    int len = sizeof(text);
    server_named(&active);
    active.using_version = &afp34;
    active.connect_state = SERVER_STATE_CONNECTED;

    if (afp_status_server(&active, text, &len) <= 0) {
        return 1;
    }

    return strstr(text, "(active)") != NULL ? 0 : 2;
}

/*!
 * @brief A 16-character machine type arrives terminated
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_machine_type_arrives_terminated(void)
{
    struct afp_server server;
    struct addrinfo ai;
    struct sockaddr_in sin;
    struct afpc_server_info info;
    server_connected(&server, &ai, &sin);
    snprintf(server.machine_type, sizeof(server.machine_type), "%s",
             "Netatalk4.7.0dev");
    afp_server_fill_basic(&server, &info);

    if (memchr(info.machine_type, '\0', sizeof(info.machine_type)) == NULL) {
        return 1;
    }

    return strncmp(info.machine_type, "Netatalk4.7.0de", 15) == 0 ? 0 : 2;
}

/* A request sent and waited for on a thread of its own. */
struct asker {
    struct afp_server *server;
    int result; /*!< the send's result or the request's, 1 until known */
};

/*!
 * @brief Send an FPGetVolParms of the test's own and wait for its reply
 *
 * @param[in,out] arg  the asker, whose result receives the request's
 * @returns NULL
 */
static void *ask_once(void *arg)
{
    struct asker *a = arg;
    struct dsi_call call;
    int rc = ring_ask(a->server, &call, afpGetVolParms, DSI_REPLY_WAIT, NULL,
                      NULL);

    if (rc == 0) {
        rc = afpc_dsi_call_wait(a->server, &call);
    }

    __atomic_store_n(&a->result, rc, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Tell whether a server's status text holds a line
 *
 * @param[in] server  the server
 * @param[in] line    the line, its newline included
 * @returns 1 when it does, 0 otherwise
 */
static int status_holds(struct afp_server *server, const char *line)
{
    static char text[8192];
    int len = sizeof(text);
    return afp_status_server(server, text, &len) > 0
           && strstr(text, line) != NULL;
}

/*!
 * @brief The request lines and the place waits come from the ring
 *
 * A replay cache of one place makes a ring of one. The test holds the wire
 * lock: the third sender has its place but no turn, and none is in queue.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_request_lines_follow_the_ring(void)
{
    struct afp_fake_server fake;
    struct addrinfo ai;
    struct sockaddr_in sin;
    struct asker first = { NULL, 1 };
    struct asker second = { NULL, 1 };
    struct asker third = { NULL, 1 };
    pthread_t first_thread;
    pthread_t second_thread;
    pthread_t third_thread;
    char line[64];
    int started = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.replay_cache = 1;
    fake.replay_cache_size = 1;
    fake.hold = afpGetVolParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    loopback_548(&ai, &sin);
    fake.server->used_address = &ai;
    first.server = fake.server;
    second.server = fake.server;
    third.server = fake.server;

    if (afpc_dsi_opensession(fake.server) != 0
            || ring_length(fake.server) != 1) {
        ret = 2;
    } else if (pthread_create(&first_thread, NULL, ask_once, &first) != 0) {
        ret = 3;
    } else {
        started = 1;

        if (afp_fake_server_wait_held(&fake) != 0) {
            ret = 4;
        } else if (pthread_create(&second_thread, NULL, ask_once, &second)
                   != 0) {
            ret = 5;
        } else {
            started = 2;
            ring_await_place_waits(fake.server, 1);
            snprintf(line, sizeof(line), "         request %u, %s\n",
                     (unsigned int) fake.server->lastrequestid,
                     afp_get_command_name(afpGetVolParms));

            if (!status_holds(fake.server,
                              "    last request id: 2 in queue: 1\n")
                    || !status_holds(fake.server, line)
                    || !status_holds(fake.server,
                                     "    waited for a place: 1\n")) {
                ret = 6;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (started > 0) {
        pthread_join(first_thread, NULL);
    }

    if (started > 1) {
        pthread_join(second_thread, NULL);
    }

    if (ret == 0 && (first.result != 0 || second.result != 0)) {
        ret = 7;
    } else if (ret == 0
               && (!status_holds(fake.server,
                                 "    last request id: 3 in queue: 0\n")
                   || status_holds(fake.server, "         request ")
                   || !status_holds(fake.server,
                                    "    waited for a place: 1\n"))) {
        ret = 8;
    }

    if (ret == 0) {
        pthread_mutex_lock(&fake.server->send_mutex);

        if (pthread_create(&third_thread, NULL, ask_once, &third) != 0) {
            ret = 9;
        } else {
            started = 3;
            ring_await_reserved(fake.server, 1);

            if (!status_holds(fake.server,
                              "    last request id: 3 in queue: 0\n")) {
                ret = 9;
            }
        }

        pthread_mutex_unlock(&fake.server->send_mutex);
    }

    if (started > 2) {
        pthread_join(third_thread, NULL);

        if (ret == 0 && third.result != 0) {
            ret = 10;
        }
    }

    fake.server->used_address = NULL;
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The request lines list a reply in its pass, not those the end freed
 *
 * The end frees the two requests behind the held reply, which stay between
 * the ring's head and its tail until that reply's pass ends.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_request_lines_skip_the_freed_requests(void)
{
    struct afp_fake_server fake;
    struct addrinfo ai;
    struct sockaddr_in sin;
    struct loop_hold held;
    struct dsi_call calls[3];
    char lines[128];
    unsigned int id = 0;
    unsigned int sent = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&held, 0, sizeof(held));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    pthread_mutex_init(&held.lock, NULL);
    pthread_cond_init(&held.cond, NULL);
    loopback_548(&ai, &sin);
    fake.server->used_address = &ai;

    if (ring_ask(fake.server, &calls[0], afpGetVolParms, DSI_REPLY_WAIT,
                 hold_the_loop, &held) == 0) {
        id = fake.server->lastrequestid;
        sent = 1;
    }

    while (sent > 0 && sent < 3
            && ring_ask(fake.server, &calls[sent], afpGetVolParms,
                        DSI_REPLY_WAIT, NULL, NULL) == 0) {
        sent++;
    }

    if (sent < 3) {
        ret = 2;
    } else {
        if (await_held_loop(&held) != 0) {
            ret = 3;
        }

        loop_disconnect(fake.server);
        snprintf(lines, sizeof(lines),
                 "in queue: 3\n         request %u, %s\n"
                 "    waited for a place: 0\n",
                 id, afp_get_command_name(afpGetVolParms));

        if (ret == 0 && !status_holds(fake.server, lines)) {
            ret = 4;
        }
    }

    release_loop(&held);

    for (unsigned int i = 0; i < sent; i++) {
        const int result = afpc_dsi_call_wait(fake.server, &calls[i]);

        if (ret == 0 && result != (i == 0 ? 0 : -EIO)) {
            ret = 5;
        }
    }

    fake.server->used_address = NULL;
    afp_fake_server_stop(&fake);
    pthread_cond_destroy(&held.cond);
    pthread_mutex_destroy(&held.lock);
    return ret;
}

/* The requests a case puts out, more than the status names */
#define REQUESTS_OUT 20U

/*!
 * @brief With 20 requests out the request lines name the first 16 and count
 *        the other 4
 *
 * The loop holds in the first reply's handler, so none is done.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_request_lines_name_16_and_count_the_rest(void)
{
    static char text[8192];
    struct afp_fake_server fake;
    struct addrinfo ai;
    struct sockaddr_in sin;
    struct loop_hold held;
    struct dsi_call calls[REQUESTS_OUT];
    int len = sizeof(text);
    unsigned int named = 0;
    unsigned int sent = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&held, 0, sizeof(held));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    pthread_mutex_init(&held.lock, NULL);
    pthread_cond_init(&held.cond, NULL);
    loopback_548(&ai, &sin);
    fake.server->used_address = &ai;

    if (ring_ask(fake.server, &calls[0], afpGetVolParms, DSI_REPLY_WAIT,
                 hold_the_loop, &held) == 0) {
        sent = 1;
    }

    while (sent > 0 && sent < REQUESTS_OUT
            && ring_ask(fake.server, &calls[sent], afpGetVolParms,
                        DSI_REPLY_WAIT, NULL, NULL) == 0) {
        sent++;
    }

    if (sent < REQUESTS_OUT) {
        ret = 2;
    } else {
        if (await_held_loop(&held) != 0
                || afp_status_server(fake.server, text, &len) <= 0) {
            ret = 3;
        }

        for (const char *p = text; (p = strstr(p, "         request "));
                p++) {
            named++;
        }

        if (ret == 0 && (named != 16
                         || !strstr(text, "in queue: 20\n")
                         || !strstr(text, "         and 4 more\n"
                                    "    waited for a place: 0\n"))) {
            ret = 4;
        }
    }

    release_loop(&held);

    for (unsigned int i = 0; i < sent; i++) {
        if (afpc_dsi_call_wait(fake.server, &calls[i]) != 0 && ret == 0) {
            ret = 5;
        }
    }

    fake.server->used_address = NULL;
    afp_fake_server_stop(&fake);
    pthread_cond_destroy(&held.cond);
    pthread_mutex_destroy(&held.lock);
    return ret;
}

/*!
 * @brief The waiters' wakes and the port's posts follow the place waits,
 *        then each ring's entries taken and made
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_counter_lines_follow_the_place_waits(void)
{
    struct afp_server server;
    struct addrinfo ai;
    struct sockaddr_in sin;
    server_connected(&server, &ai, &sin);
    server.ring.place_waits = 1;
    server.ring.place_wakes = 2;
    server.ring.call_wakes = 3;
    server.port.posts = 5;
    server.port.pops = 4;
    server.ahead_ring.taken = 6;
    server.ahead_ring.made = 7;
    server.behind_ring.taken = 8;
    server.behind_ring.made = 9;
    return status_holds(&server, "    waited for a place: 1\n"
                                 "    woken for a place: 2\n"
                                 "    woken for a reply: 3\n"
                                 "    posts to the deferred sender: 5\n"
                                 "    posts off the list: 4\n"
                                 "    read-ahead windows: 6 taken, 7 made\n"
                                 "    write-behind entries: 8 taken, 9 made\n"
                                 "    transfer: ") ? 0 : 1;
}

/*!
 * @brief Whether a session's status text holds a line of its volume
 *
 * @param[in,out] fake  the fake server, whose volume is listed for the text
 * @param[in]     line  the line, its newline included
 * @returns 1 when it does, 0 otherwise
 */
static int volume_status_holds(struct afp_fake_server *fake, const char *line)
{
    struct addrinfo ai;
    struct sockaddr_in sin;
    int holds;
    loopback_548(&ai, &sin);
    fake->server->used_address = &ai;
    fake->server->volumes = &fake->volume;
    fake->server->num_volumes = 1;
    fake->volume.attached = AFP_VOLUME_ATTACHED;
    holds = status_holds(fake->server, line);
    fake->server->used_address = NULL;
    fake->server->volumes = NULL;
    fake->server->num_volumes = 0;
    return holds;
}

/*!
 * @brief A mount's counts show in its volume's lines, none where it has none,
 *        and a sender that could not start says so
 *
 * @param[in] leg  0 for the sender made, 1 for an AFP 2 server, 2 for the
 *                 sender's make failing
 * @returns 0, or the number of the step that failed
 */
static int utest_volume_lines_show_the_counts(int leg)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    int counted;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = 64 * 1024;

    if (leg == 1) {
        fake.server->using_version = &afp22;
    }

    sender_failure = leg == 2 ? EAGAIN : 0;
    ml_start_deferred_sender(&fake.volume, 16, 4, 2);
    sender_failure = 0;
    counted = volume_status_holds(&fake, "    readahead: 16 requests\n"
                                         "    prefetch: files to 128 KiB\n"
                                         "    writebehind: 4 requests\n");

    if (counted != (leg == 0)) {
        ret = 2;
    } else if (leg > 0 && (volume_status_holds(&fake, "    readahead: ")
                           || volume_status_holds(&fake, "    prefetch: ")
                           || volume_status_holds(&fake, "    writebehind: "))) {
        ret = 3;
    } else if (volume_status_holds(&fake, "    readahead and writebehind: "
                                   "off, the sender thread could not start\n")
               != (leg == 2)) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Run the status text checks as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    afpc_set_test_point(test_points);
    TEST_int(utest_text_ends_within_its_buffer(), 0,
             "the status text ends within a 96-byte buffer");
    TEST_int(utest_text_names_the_port(), 0,
             "the connection line names the address's port");
    TEST_int(utest_connecting_server_names_its_state(), 0,
             "a server on its first connect reads as connecting");
    TEST_int(utest_reopening_server_names_its_state(), 0,
             "a server whose session is opening again reads as connecting");
    TEST_int(utest_failed_server_reads_disconnected(), 0,
             "a server whose status read failed reads as disconnected");
    TEST_int(utest_server_without_address_reads_active(), 0,
             "a connected server with no address reads as active");
    TEST_int(utest_machine_type_arrives_terminated(), 0,
             "a 16-character machine type arrives terminated");
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_request_lines_follow_the_ring(), 0,
             "the request lines and the place waits come from the ring");
    TEST_int(utest_request_lines_skip_the_freed_requests(), 0,
             "the request lines list a reply in its pass, not the requests "
             "the end freed behind it");
    TEST_int(utest_request_lines_name_16_and_count_the_rest(), 0,
             "with 20 requests out the request lines name the first 16 and "
             "count the other 4");
    TEST_int(utest_counter_lines_follow_the_place_waits(), 0,
             "the waiters' wakes and the port's posts follow the place "
             "waits, then each ring's entries");
    TEST_int(utest_volume_lines_show_the_counts(0), 0,
             "a mount's counts show in its volume's lines");
    TEST_int(utest_volume_lines_show_the_counts(1), 0,
             "an AFP 2 mount, which neither reads ahead nor writes behind, "
             "shows no count");
    TEST_int(utest_volume_lines_show_the_counts(2), 0,
             "a mount whose deferred sender could not start says so");
    return test_tap_finish();
}
