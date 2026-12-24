/*
    test_dsi_recv.c: the DSI receive path of a session

    Copyright (C) 2026 Andy Lemin (andylemin)

    This program can be distributed under the terms of the GNU GPL.
    See the file COPYING.
*/

/*!
 * @file
 * @brief Unit tests of a session's DSI sends, receive path and connect
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "afp_fake_server.h"
#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/dsi.h"
#include "lib/dsi_protocol.h"
#include "lib/mapping.h"
#include "lib/utils.h"
#include "login_password.h"
#include "ring_helpers.h"
#include "tap.h"

/* Whether a log message has told of a connection a failed send ends. */
static int logged_send_end;

/* The lines the cases count, which the loop's thread logs too. */
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned int logged_unanswered;
static char last_unanswered[256];
static unsigned int logged_no_slot;
static int no_slot_level;
static char last_no_slot[256];
static unsigned int logged_warnings;
static char last_warning[256];
/* A server whose connection ends at the line of a reply cut short, as
 * another thread's end would land during that pass, or NULL */
static struct afp_server *end_at_cut;
/* A call the line of a read reply with no buffer runs on its pass's thread,
 * which holds the reply's slot until the call returns, and its context */
static void (*at_no_buffer)(void *context);
static void *no_buffer_context;

/*!
 * @brief Swallow a log message, noting the lines the cases count
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  the line's level
 * @param[in] message   the line
 */
static void discard_log(void *priv, enum logtypes logtype, int loglevel,
                        const char *message)
{
    struct afp_server *ended = NULL;
    void (*call)(void *context) = NULL;
    void *context = NULL;
    (void) priv;
    (void) logtype;

    if (strstr(message, "ending the connection") != NULL) {
        __atomic_store_n(&logged_send_end, 1, __ATOMIC_RELEASE);
    }

    pthread_mutex_lock(&log_lock);

    if (loglevel <= LOG_WARNING) {
        logged_warnings++;
        snprintf(last_warning, sizeof(last_warning), "%s", message);
    }

    if (strstr(message, " unanswered for ") != NULL) {
        logged_unanswered++;
        snprintf(last_unanswered, sizeof(last_unanswered), "%s", message);
    } else if (strstr(message, " answers no request") != NULL) {
        logged_no_slot++;
        no_slot_level = loglevel;
        snprintf(last_no_slot, sizeof(last_no_slot), "%s", message);
    } else if (strstr(message, " while reading AFP packet") != NULL) {
        ended = end_at_cut;
        end_at_cut = NULL;
    } else if (strstr(message, "No buffer allocated") != NULL) {
        call = at_no_buffer;
        context = no_buffer_context;
        at_no_buffer = NULL;
    }

    pthread_mutex_unlock(&log_lock);

    if (ended) {
        afpc_dsi_end_ring(ended, afp_server_connection_generation(ended),
                          -EIO);
    }

    if (call) {
        call(context);
    }
}

/*!
 * @brief Forget the lines noted so far
 */
static void forget_log(void)
{
    pthread_mutex_lock(&log_lock);
    logged_unanswered = 0;
    last_unanswered[0] = '\0';
    logged_no_slot = 0;
    no_slot_level = -1;
    last_no_slot[0] = '\0';
    logged_warnings = 0;
    last_warning[0] = '\0';
    pthread_mutex_unlock(&log_lock);
}

/*!
 * @brief Count the lines that named an unanswered request, and give the last
 *
 * @param[out] line  receives the last such line, or NULL
 * @param[in]  size  bytes of line
 * @returns the lines since forget_log()
 */
static unsigned int unanswered_lines(char *line, size_t size)
{
    unsigned int count;
    pthread_mutex_lock(&log_lock);
    count = logged_unanswered;

    if (line) {
        snprintf(line, size, "%s", last_unanswered);
    }

    pthread_mutex_unlock(&log_lock);
    return count;
}

/*!
 * @brief Count the lines at LOG_WARNING or above
 *
 * @returns the lines since forget_log()
 */
static unsigned int warning_lines(void)
{
    unsigned int count;
    pthread_mutex_lock(&log_lock);
    count = logged_warnings;
    pthread_mutex_unlock(&log_lock);
    return count;
}

/*!
 * @brief Count the lines of a reply that answers no request
 *
 * @returns the lines since forget_log()
 */
static unsigned int no_slot_lines(void)
{
    unsigned int count;
    pthread_mutex_lock(&log_lock);
    count = logged_no_slot;
    pthread_mutex_unlock(&log_lock);
    return count;
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = discard_log,
};

/*!
 * @brief Wait for the loop's start on a thread of its own, then count it
 *
 * @param[in,out] started  the count of threads the start has woken
 * @returns NULL
 */
static void *wait_for_loop(void *started)
{
    afp_wait_for_started_loop();
    __atomic_add_fetch((int *) started, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Sleep for a number of milliseconds
 *
 * @param[in] ms  milliseconds to sleep
 */
static void sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* The loop the first case starts, which the last case ends and joins. */
static pthread_t loop_thread;
static int loop_started;

/*!
 * @brief The loop's start wakes every thread waiting for it
 *
 * The count, not a join, is the check, and outlives the call: a waiter that
 * never wakes would hang a join. The loop it starts serves the later tests.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_loop_start_wakes_every_waiter(void)
{
    static int started;
    pthread_t waiters[2];

    if (pthread_create(&waiters[0], NULL, wait_for_loop, &started) != 0
            || pthread_create(&waiters[1], NULL, wait_for_loop, &started)
            != 0) {
        return 1;
    }

    sleep_ms(100);

    if (afp_main_quick_startup(&loop_thread) != 0) {
        return 2;
    }

    loop_started = 1;

    for (int i = 0;
            i < 200 && __atomic_load_n(&started, __ATOMIC_ACQUIRE) < 2; i++) {
        sleep_ms(10);
    }

    if (__atomic_load_n(&started, __ATOMIC_ACQUIRE) != 2) {
        return 3;
    }

    pthread_join(waiters[0], NULL);
    pthread_join(waiters[1], NULL);
    return 0;
}

/*!
 * @brief The loop's wake-up keeps its handler through a delivery
 *
 * A handler a delivery resets, or one the signal interrupts, leaves a
 * second wake-up to its default action, which ends the process. The loop
 * the first test started installed it; one wake-up reaches it before the
 * check.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_wake_up_keeps_its_handler(void)
{
    struct sigaction wake;
    signal_main_thread();
    sleep_ms(100);

    if (sigaction(SIGUSR2, NULL, &wake) != 0) {
        return 1;
    }

    if (wake.sa_handler == SIG_DFL || wake.sa_handler == SIG_IGN) {
        return 2;
    }

    return (wake.sa_flags & (SA_RESETHAND | SA_NODEFER)) != 0 ? 3 : 0;
}

/* The byte that fills the guard after a session's receive buffer. */
#define BUFFER_GUARD 0xa5

/* A session whose socket's other end the test holds, so the test plays
 * the server: it writes frames to peer and runs the receiver on server. */
struct session {
    struct afp_server *server;
    int peer;
};

/*!
 * @brief Release a session's server
 *
 * The ring's end first fails the calls a test leaves, which are on its stack.
 *
 * @param[in,out] s  the session
 */
static void session_close(struct session *s)
{
    afpc_dsi_end_ring(s->server, afp_server_connection_generation(s->server),
                      -EIO);

    if (s->server->fd >= 0) {
        close(s->server->fd);
    }

    if (s->peer >= 0) {
        close(s->peer);
    }

    afp_server_release(s->server);
}

/*!
 * @brief Open a session on a socket pair, its server connected
 *
 * The receive buffer is followed by a guard as long, which buffer_kept()
 * reads.
 *
 * @param[out] s        receives the session
 * @param[in]  bufsize  size of the server's receive buffer
 * @returns 0, or -1
 */
static int session_open(struct session *s, int bufsize)
{
    int fds[2];

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        return -1;
    }

    s->server = afp_server_init(NULL);

    if (s->server == NULL) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }

    /* Generation 0 is the ring's ended one, which takes no request. */
    afpc_dsi_next_generation(s->server);
    s->server->fd = fds[0];
    s->peer = fds[1];
    free(s->server->incoming_buffer);
    s->server->incoming_buffer = calloc(2, (size_t) bufsize);
    s->server->bufsize = bufsize;
    s->server->connect_state = SERVER_STATE_CONNECTED;
    s->server->quantum = 65536;

    if (s->server->incoming_buffer == NULL) {
        session_close(s);
        return -1;
    }

    memset(s->server->incoming_buffer + bufsize, BUFFER_GUARD,
           (size_t) bufsize);
    return 0;
}

/*!
 * @brief Read len bytes of a socket, a read at a time
 *
 * Each read frees room for the sender at once; a read that waits for all its
 * bytes may not until it returns, on some systems.
 *
 * @param[in]  fd   the socket, whose reads limit_reads() may limit
 * @param[out] buf  receives the bytes
 * @param[in]  len  bytes to read
 * @returns 0, or -1 when the stream ends or a read fails or times out first
 */
static int recv_whole(int fd, void *buf, size_t len)
{
    for (size_t done = 0; done < len;) {
        ssize_t n = recv(fd, (char *) buf + done, len - done, 0);

        if (n <= 0) {
            return -1;
        }

        done += (size_t) n;
    }

    return 0;
}

/*!
 * @brief Read and drop bytes of a frame at the server's end of a session
 *
 * @param[in] peer  the server's end
 * @param[in] len   bytes to read
 * @returns 0, or -1 when they do not come whole
 */
static int take_bytes(int peer, size_t len)
{
    char payload[4096];

    for (size_t left = len; left > 0;) {
        size_t piece = left < sizeof(payload) ? left : sizeof(payload);

        if (recv_whole(peer, payload, piece) != 0) {
            return -1;
        }

        left -= piece;
    }

    return 0;
}

/*!
 * @brief Read a request's frame at the server's end of a session
 *
 * @param[in]  peer  the server's end
 * @param[out] head  receives the request's DSI header
 * @returns 0, or -1 when the frame does not come whole
 */
static int take_request(int peer, struct dsi_header *head)
{
    if (recv_whole(peer, head, sizeof(*head)) != 0) {
        return -1;
    }

    return take_bytes(peer, ntohl(head->length));
}

/*!
 * @brief Send a request and read its frame at the server's end
 *
 * @param[in]  s        the session
 * @param[out] call     the request's record, on the caller's stack
 * @param[in]  command  its AFP command
 * @param[in]  other    what its reply handler receives, or a read's buffer
 * @param[in]  handler  its reply handler, or NULL for one that reads nothing
 * @param[out] id       receives the request ID its frame carries
 * @returns 0, or -1 when the send fails or its frame does not come
 */
static int ask(const struct session *s, struct dsi_call *call,
               unsigned char command, void *other,
               afpc_dsi_reply_handler handler, unsigned short *id)
{
    struct dsi_header head;

    if (ring_ask(s->server, call, command, DSI_REPLY_WAIT, handler, other) != 0
            || take_request(s->peer, &head) != 0) {
        return -1;
    }

    *id = ntohs(head.requestid);
    return 0;
}

/*!
 * @brief A DSI header that announces length payload bytes
 *
 * @param[in] flags    the header's flags
 * @param[in] command  its DSI command
 * @param[in] id       its request ID
 * @param[in] length   payload bytes it announces
 * @returns the header
 */
static struct dsi_header dsi_header_of(uint8_t flags, uint8_t command,
                                       unsigned short id, uint32_t length)
{
    struct dsi_header header;
    memset(&header, 0, sizeof(header));
    header.flags = flags;
    header.command = command;
    header.requestid = htons(id);
    header.length = htonl(length);
    return header;
}

/*!
 * @brief Write a DSI header that announces length payload bytes
 *
 * @param[in] peer     the server's end of the session
 * @param[in] flags    the header's flags
 * @param[in] command  its DSI command
 * @param[in] id       its request ID
 * @param[in] length   payload bytes it announces
 * @returns 0, or -1
 */
static int send_header(int peer, uint8_t flags, uint8_t command,
                       unsigned short id, uint32_t length)
{
    struct dsi_header header = dsi_header_of(flags, command, id, length);
    return write(peer, &header, sizeof(header)) == (ssize_t) sizeof(header)
           ? 0 : -1;
}

/*!
 * @brief Write a DSI frame, its header and its payload
 *
 * @param[in] peer     the server's end of the session
 * @param[in] flags    the header's flags
 * @param[in] command  its DSI command
 * @param[in] id       its request ID
 * @param[in] payload  the payload, or NULL
 * @param[in] len      bytes of payload
 * @returns 0, or -1
 */
static int send_frame(int peer, uint8_t flags, uint8_t command,
                      unsigned short id, const void *payload, uint32_t len)
{
    if (send_header(peer, flags, command, id, len) != 0) {
        return -1;
    }

    if (len > 0 && write(peer, payload, len) != (ssize_t) len) {
        return -1;
    }

    return 0;
}

/*!
 * @brief Run the receiver while the socket holds data, as the loop thread
 *        would
 *
 * The test writes its frames before the call, so after the first pass an
 * empty socket ends the run.
 *
 * @param[in,out] server  server whose stream to read
 * @returns 0, or the first negative result, which ends the run
 */
static int receive_all(struct afp_server *server)
{
    struct pollfd pfd;
    int rc = 0;
    int wait_ms = 200;
    pfd.fd = server->fd;
    pfd.events = POLLIN;

    while (poll(&pfd, 1, wait_ms) == 1 && (pfd.revents & POLLIN)) {
        rc = afpc_dsi_recv(server);

        if (rc < 0) {
            return rc;
        }

        wait_ms = 0;
    }

    return rc;
}

/*!
 * @brief Tell whether the receiver kept inside a session's receive buffer
 *
 * @param[in] s  the session
 * @returns 1 when the guard after the buffer is whole, 0 otherwise
 */
static int buffer_kept(const struct session *s)
{
    const unsigned char *buffer =
        (const unsigned char *) s->server->incoming_buffer;

    for (int i = s->server->bufsize; i < 2 * s->server->bufsize; i++) {
        if (buffer[i] != BUFFER_GUARD) {
            return 0;
        }
    }

    return 1;
}

/*!
 * @brief A tickle carrying a pending request's id is not its reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_tickle_with_pending_id_is_a_request(void)
{
    struct session s;
    struct dsi_call pending;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &pending, afpGetVolParms, NULL, NULL, &id) != 0) {
        ret = 2;
    } else if (send_frame(s.peer, DSI_REQUEST, DSI_DSITickle, id, NULL, 0)
               != 0) {
        ret = 3;
    } else if (receive_all(s.server) != 0) {
        ret = 4;
    } else if (afpc_dsi_call_done(s.server, &pending) != 0) {
        ret = 5;
    } else if (ring_out(s.server) != 1) {
        ret = 6;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A command frame with request flags is read and dropped with no warning
 *
 * afpd sends none.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_request_flag_command_is_dropped(void)
{
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    forget_log();

    if (send_frame(s.peer, DSI_REQUEST, DSI_DSICommand, 99, "abcd", 4)
            != 0) {
        ret = 2;
    } else if (receive_all(s.server) != 0) {
        ret = 3;
    } else if (s.server->data_read != 0) {
        ret = 4;
    } else if (s.server->stats.runt_packets != 1) {
        ret = 5;
    } else if (warning_lines() != 0) {
        ret = 6;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A frame with a command DSI does not define ends the session
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_undefined_command_ends_session(void)
{
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (send_frame(s.peer, DSI_REQUEST, 9, 100, NULL, 0) != 0) {
        ret = 2;
    } else if (receive_all(s.server) != -1) {
        ret = 3;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Flags that are neither a request's nor a reply's end the session
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_undefined_flags_end_session(void)
{
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (send_frame(s.peer, 2, DSI_DSICommand, 101, "abcd", 4) != 0) {
        ret = 2;
    } else if (receive_all(s.server) != -1) {
        ret = 3;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A read reply shorter than its buffer's data ends the session
 *
 * Nothing is read into the buffer.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_short_read_reply_ends_session(void)
{
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    char data[64];
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    rx.data = data;
    rx.maxsize = sizeof(data);
    rx.size = 10;
    rx.errorcode = 0;

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0) {
        ret = 2;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, "wxyz", 4)
               != 0) {
        ret = 3;
    } else if (receive_all(s.server) != -1) {
        ret = 4;
    } else if (rx.size != 10) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A read reply longer than its buffer ends the session
 *
 * No byte is read first.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_long_read_reply_ends_session(void)
{
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    char data[64];
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    rx.data = data;
    rx.maxsize = sizeof(data);
    rx.size = 0;
    rx.errorcode = 0;

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0) {
        ret = 2;
    } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, id, 8192) != 0
               || write(s.peer, "wxyz", 4) != 4) {
        ret = 3;
    } else if (receive_all(s.server) != -1) {
        ret = 4;
    } else if (rx.size != 0) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A read reply with no buffer fails
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_without_buffer_fails(void)
{
    struct session s;
    struct dsi_call pending;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &pending, afpReadExt, NULL, NULL, &id) != 0) {
        ret = 2;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, "wxyz", 4)
               != 0) {
        ret = 3;
    } else if (receive_all(s.server) != -1) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Count a reply, as a request's reply handler
 *
 * @param[in]     server   unused
 * @param[in]     buffer   unused
 * @param[in]     size     unused
 * @param[in,out] context  the count
 * @returns 0
 */
static int record_reply(struct afp_server *server, char *buffer,
                        unsigned int size, void *context)
{
    (void) server;
    (void) buffer;
    (void) size;
    *(int *) context += 1;
    return 0;
}

/*!
 * @brief A reply's header and payload, waiting together, take one pass
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reply_and_its_payload_take_one_pass(void)
{
    struct session s;
    struct dsi_call pending;
    unsigned short id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &pending, afpGetVolParms, &replies, record_reply, &id) != 0) {
        ret = 2;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, "abcdefgh", 8)
               != 0) {
        ret = 3;
    } else if (afpc_dsi_recv(s.server) != 0) {
        ret = 4;
    } else if (replies != 1 || afpc_dsi_call_done(s.server, &pending) != 1
               || s.server->data_read != 0) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A read reply's header and payload, waiting together, take one pass
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_reply_takes_one_pass(void)
{
    static char payload[4096];
    static char got[sizeof(payload)];
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (char)(i * 3 + 7);
    }

    memset(&rx, 0, sizeof(rx));
    rx.data = got;
    rx.maxsize = sizeof(got);

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0) {
        ret = 2;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, payload,
                          sizeof(payload)) != 0) {
        ret = 3;
    } else if (afpc_dsi_recv(s.server) != 0) {
        ret = 4;
    } else if (afpc_dsi_call_done(s.server, &pending) != 1
               || rx.size != sizeof(payload)
               || memcmp(got, payload, sizeof(payload)) != 0) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief An attention's header and flags, waiting together, take one pass
 *
 * A volume's change asks no message and starts no shutdown.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_attention_takes_one_pass(void)
{
    uint16_t flags = htons(AFPATTN_VOLCHANGED);
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (send_frame(s.peer, DSI_REQUEST, DSI_DSIAttention, 1, &flags,
                   sizeof(flags)) != 0) {
        ret = 2;
    } else if (afpc_dsi_recv(s.server) != 0) {
        ret = 3;
    } else if (s.server->data_read != 0 || s.server->discard_remaining != 0
               || recv(s.server->fd, &flags, 1, MSG_PEEK | MSG_DONTWAIT)
               != -1) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A tickle, which has no payload, takes one pass
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_tickle_takes_one_pass(void)
{
    struct dsi_header head;
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (send_frame(s.peer, DSI_REQUEST, DSI_DSITickle, 1, NULL, 0) != 0) {
        ret = 2;
    } else if (afpc_dsi_recv(s.server) != 0) {
        ret = 3;
    } else if (s.server->data_read != 0) {
        ret = 4;
    } else if (recv(s.peer, &head, sizeof(head), MSG_DONTWAIT)
               != (ssize_t) sizeof(head) || head.command != DSI_DSITickle) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A dropped frame's header pass takes no byte of its payload, and the
 *        next pass discards it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_dropped_frames_payload_goes_on_the_next_pass(void)
{
    char payload[100];
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(payload, 'd', sizeof(payload));
    forget_log();

    /* A reply no request waits for */
    if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, 5, payload,
                   sizeof(payload)) != 0) {
        ret = 2;
    } else if (afpc_dsi_recv(s.server) != 0) {
        ret = 3;
    } else if (s.server->data_read != 0
               || s.server->discard_remaining != sizeof(payload)) {
        ret = 4;
    } else if (afpc_dsi_recv(s.server) != 0) {
        ret = 5;
    } else if (s.server->discard_remaining != 0
               || s.server->data_read != 0 || warning_lines() != 0) {
        ret = 6;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A header whose payload is not there yet ends its pass with no
 *        wait, and the payload's arrival completes the reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_payload_not_there_yet_ends_the_pass(void)
{
    struct session s;
    struct dsi_call pending;
    unsigned short id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &pending, afpGetVolParms, &replies, record_reply, &id) != 0) {
        ret = 2;
    } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, id, 8) != 0) {
        ret = 3;
    } else if (afpc_dsi_recv(s.server) != 0) {
        ret = 4;
    } else if (replies != 0
               || s.server->data_read != (int) sizeof(struct dsi_header)) {
        ret = 5;
    } else if (write(s.peer, "abcdefgh", 8) != 8) {
        ret = 6;
    } else if (afpc_dsi_recv(s.server) != 0) {
        ret = 7;
    } else if (replies != 1 || afpc_dsi_call_done(s.server, &pending) != 1) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief An orphan reply larger than the buffer is drained, with no warning
 *
 * The frame after it is served.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_orphan_oversize_reply_is_dropped(void)
{
    struct session s;
    struct dsi_call pending;
    char payload[5000];
    unsigned short id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(payload, 'p', sizeof(payload));
    forget_log();

    if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, 5, payload,
                   sizeof(payload)) != 0) {
        ret = 2;
        goto out;
    }

    if (receive_all(s.server) != 0) {
        ret = 3;
        goto out;
    }

    if (s.server->data_read != 0 || s.server->stats.runt_packets != 1
            || warning_lines() != 0) {
        ret = 4;
        goto out;
    }

    if (ask(&s, &pending, afpGetVolParms, &replies, record_reply, &id) != 0) {
        ret = 5;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, NULL, 0)
               != 0) {
        ret = 6;
    } else if (receive_all(s.server) != 0) {
        ret = 7;
    } else if (replies != 1 || afpc_dsi_call_done(s.server, &pending) != 1) {
        ret = 8;
    } else if (!buffer_kept(&s)) {
        ret = 9;
    }

out:
    session_close(&s);
    return ret;
}

/*!
 * @brief The rest of a read reply whose call was given up is drained
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_abandoned_read_rest_is_dropped(void)
{
    struct session s;
    struct dsi_call pending;
    struct dsi_call later;
    struct afp_rx_buffer rx;
    char data[5000];
    char payload[5000];
    unsigned short id = 0;
    unsigned short later_id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    rx.data = data;
    rx.maxsize = sizeof(data);
    rx.size = 0;
    rx.errorcode = 0;
    memset(payload, 'p', sizeof(payload));

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0
            || send_header(s.peer, DSI_REPLY, DSI_DSICommand, id,
                           sizeof(payload)) != 0
            || write(s.peer, payload, 100) != 100) {
        ret = 2;
        goto out;
    }

    if (receive_all(s.server) != 0 || rx.size != 100) {
        ret = 3;
        goto out;
    }

    afpc_dsi_call_give_up(s.server, &pending);

    if (write(s.peer, payload + 100, sizeof(payload) - 100)
            != (ssize_t)(sizeof(payload) - 100)) {
        ret = 4;
        goto out;
    }

    if (ask(&s, &later, afpGetVolParms, &replies, record_reply, &later_id)
            != 0
            || send_frame(s.peer, DSI_REPLY, DSI_DSICommand, later_id, "abcd",
                          4) != 0) {
        ret = 5;
    } else if (receive_all(s.server) != 0) {
        ret = 6;
    } else if (replies != 1) {
        ret = 7;
    } else if (rx.size != 100 || s.server->data_read != 0) {
        ret = 8;
    } else if (!buffer_kept(&s)) {
        ret = 9;
    }

out:
    session_close(&s);
    return ret;
}

/* A read buffer's take hook: its calls, and the buffer it gives, or NULL */
struct take_hook {
    unsigned int calls;
    char *buffer;
};

/*!
 * @brief Give a read's buffer, as a window's place takes its quantum
 *
 * @param[in]     server  unused
 * @param[in,out] arg     the hook
 * @returns the hook's buffer, NULL for no memory
 */
static void *take_from_hook(struct afp_server *server, void *arg)
{
    struct take_hook *h = arg;
    (void) server;
    h->calls++;
    return h->buffer;
}

/*!
 * @brief A read whose take finds no memory fails -ENOMEM; the stream goes on
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_with_no_memory_fails_and_keeps_the_stream(void)
{
    struct session s;
    struct dsi_call pending;
    struct dsi_call later;
    struct afp_rx_buffer rx;
    struct take_hook hook = { 0, NULL };
    char payload[64];
    unsigned int generation;
    unsigned short id = 0;
    unsigned short later_id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(&rx, 0, sizeof(rx));
    rx.maxsize = sizeof(payload);
    rx.take = take_from_hook;
    rx.take_arg = &hook;
    memset(payload, 'q', sizeof(payload));
    generation = afp_server_connection_generation(s.server);

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0
            || ask(&s, &later, afpGetVolParms, &replies, record_reply,
                   &later_id) != 0
            || send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, payload,
                          sizeof(payload)) != 0
            || send_frame(s.peer, DSI_REPLY, DSI_DSICommand, later_id, NULL,
                          0) != 0) {
        ret = 2;
    } else if (receive_all(s.server) != 0) {
        ret = 3;
    } else if (afpc_dsi_call_done(s.server, &pending) != 1
               || pending.result != -ENOMEM) {
        ret = 4;
    } else if (hook.calls != 1 || rx.size != 0 || rx.data != NULL) {
        ret = 5;
    } else if (replies != 1 || afpc_dsi_call_done(s.server, &later) != 1
               || afp_server_connection_generation(s.server) != generation) {
        ret = 6;
    } else if (!buffer_kept(&s)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A take runs once, at a reply's first pass, and not for an empty reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_take_hook_runs_at_the_first_pass_alone(void)
{
    static char quantum[3 * 1024];
    char part[1024];
    struct session s;
    struct dsi_call pending;
    struct dsi_call empty;
    struct afp_rx_buffer rx;
    struct afp_rx_buffer empty_rx;
    struct take_hook hook = { 0, quantum };
    struct take_hook empty_hook = { 0, quantum };
    struct dsi_header head;
    unsigned short id = 0;
    unsigned short empty_id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(&rx, 0, sizeof(rx));
    rx.maxsize = sizeof(quantum);
    rx.take = take_from_hook;
    rx.take_arg = &hook;
    empty_rx = rx;
    empty_rx.take_arg = &empty_hook;
    memset(part, 'r', sizeof(part));
    head = dsi_header_of(DSI_REPLY, DSI_DSICommand, 0, sizeof(quantum));

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0
            || ask(&s, &empty, afpReadExt, &empty_rx, NULL, &empty_id) != 0) {
        ret = 2;
    } else {
        head.requestid = htons(id);

        if (write(s.peer, &head, sizeof(head)) != (ssize_t) sizeof(head)
                || afpc_dsi_recv(s.server) != 0) {
            ret = 3;
        }

        for (int i = 0; ret == 0 && i < 3; i++) {
            if (write(s.peer, part, sizeof(part)) != (ssize_t) sizeof(part)
                    || afpc_dsi_recv(s.server) != 0) {
                ret = 4;
            }
        }
    }

    if (ret == 0 && (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, empty_id,
                                NULL, 0) != 0
                     || receive_all(s.server) != 0)) {
        ret = 5;
    } else if (ret == 0 && (afpc_dsi_call_done(s.server, &pending) != 1
                            || pending.result != 0
                            || rx.size != sizeof(quantum)
                            || rx.data != quantum || hook.calls != 1)) {
        ret = 6;
    } else if (ret == 0 && (afpc_dsi_call_done(s.server, &empty) != 1
                            || empty_hook.calls != 0
                            || empty_rx.data != NULL)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A reply larger than the buffer fails its request with EIO
 *
 * The reply itself is dropped.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_oversize_reply_fails_its_request(void)
{
    struct session s;
    struct dsi_call pending;
    char payload[5000];
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(payload, 'p', sizeof(payload));

    if (ask(&s, &pending, afpGetVolParms, NULL, NULL, &id) != 0) {
        ret = 2;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, payload,
                          sizeof(payload)) != 0) {
        ret = 3;
    } else if (receive_all(s.server) != 0) {
        ret = 4;
    } else if (afpc_dsi_call_done(s.server, &pending) != 1
               || afpc_dsi_call_wait(s.server, &pending) != -EIO) {
        ret = 5;
    } else if (s.server->data_read != 0) {
        ret = 6;
    } else if (!buffer_kept(&s)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A frame longer than the buffer and the quantum ends the session
 *
 * No read asks for more than the quantum, so such a length is bytes of no
 * frame.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_frame_over_the_quantum_ends_session(void)
{
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, 102,
                    s.server->quantum + 1) != 0
            || write(s.peer, "wxyz", 4) != 4) {
        ret = 2;
    } else if (receive_all(s.server) != -1) {
        ret = 3;
    }

    session_close(&s);
    return ret;
}

/* The waits for a connection go in slices, each poll() looking afresh: OpenBSD
 * 8.0 can leave a sleeping accept() unwoken by a connection that completed. */
#define SOCKET_SLICE_MS 50
#define SOCKET_WAIT_MS 5000

/* A listening socket on the loopback address, at a port the system picks,
 * for a server the test connects as afp_server_connect() does. */
struct listener {
    struct sockaddr_in addr;
    struct addrinfo ai;
    int fd;
};

/*!
 * @brief Close a listener
 *
 * @param[in] l  the listener
 */
static void listener_close(struct listener *l)
{
    close(l->fd);
}

/*!
 * @brief Listen on the loopback address
 *
 * @param[out] l  receives the listener
 * @returns 0, or -1
 */
static int listener_open(struct listener *l)
{
    socklen_t len = sizeof(l->addr);
    memset(&l->addr, 0, sizeof(l->addr));
    l->addr.sin_family = AF_INET;
    l->addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    l->fd = socket(AF_INET, SOCK_STREAM, 0);

    if (l->fd < 0) {
        return -1;
    }

    if (fcntl(l->fd, F_SETFL, O_NONBLOCK) != 0
            || bind(l->fd, (struct sockaddr *) &l->addr, sizeof(l->addr)) != 0
            || getsockname(l->fd, (struct sockaddr *) &l->addr, &len) != 0
            || listen(l->fd, 4) != 0) {
        listener_close(l);
        return -1;
    }

    memset(&l->ai, 0, sizeof(l->ai));
    l->ai.ai_family = AF_INET;
    l->ai.ai_socktype = SOCK_STREAM;
    l->ai.ai_protocol = IPPROTO_TCP;
    l->ai.ai_addr = (struct sockaddr *) &l->addr;
    l->ai.ai_addrlen = sizeof(l->addr);
    return 0;
}

/*!
 * @brief Accept a connection on a listener, within SOCKET_WAIT_MS
 *
 * @param[in] fd  the listener, non-blocking
 * @returns the connection's descriptor, in blocking mode, or -1
 */
static int accept_within(int fd)
{
    for (int waited = 0; waited < SOCKET_WAIT_MS; waited += SOCKET_SLICE_MS) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        int peer = accept(fd, NULL, NULL);

        if (peer >= 0) {
            /* The BSDs give the connection the listener's O_NONBLOCK. */
            fcntl(peer, F_SETFL, fcntl(peer, F_GETFL, 0) & ~O_NONBLOCK);
            return peer;
        }

        /* A connection its client ended before the accept is gone. */
        if (errno != EAGAIN && errno != EINTR && errno != ECONNABORTED
                && errno != EPROTO) {
            return -1;
        }

        poll(&pfd, 1, SOCKET_SLICE_MS);
    }

    errno = ETIMEDOUT;
    return -1;
}

/*! A run of the receiver on its own thread, and its result. */
struct receive_call {
    struct afp_server *server;
    int started; /*!< 1 once the thread runs the receiver */
    int result;
};

/*!
 * @brief Run the receiver once, as the loop thread does when it wakes
 *
 * @param[in,out] arg  the call, whose result receives the receiver's
 * @returns NULL
 */
static void *receive_once(void *arg)
{
    struct receive_call *call = arg;
    __atomic_store_n(&call->started, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&call->result, afpc_dsi_recv(call->server),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Run the receiver once its socket reports readable, as the loop
 *        thread does
 *
 * The receiver never waits for bytes, so the thread waits for the socket
 * first, 10 s at most. It polls a duplicate of the descriptor: the loop
 * closes a connection's descriptor itself between its passes, but here a
 * connect closes it at once, and another socket could take its number. A
 * connection shut down before the poll ends it as one shut down during it.
 *
 * @param[in,out] arg  the call, whose result receives the receiver's
 * @returns NULL
 */
static void *receive_when_ready(void *arg)
{
    struct receive_call *call = arg;
    struct pollfd pfd;
    pfd.fd = dup(__atomic_load_n(&call->server->fd, __ATOMIC_ACQUIRE));
    pfd.events = POLLIN;
    __atomic_store_n(&call->started, 1, __ATOMIC_RELEASE);
    poll(&pfd, 1, 10000);

    if (pfd.fd >= 0) {
        close(pfd.fd);
    }

    __atomic_store_n(&call->result, afpc_dsi_recv(call->server),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Wait for a receiver's thread to reach its wait or its read
 *
 * The thread has started once it sets the flag, and is there 100 ms later.
 *
 * @param[in] call  the receiver's call
 */
static void wait_for_receiver(struct receive_call *call)
{
    for (int i = 0; i < 200
            && !__atomic_load_n(&call->started, __ATOMIC_ACQUIRE); i++) {
        sleep_ms(10);
    }

    sleep_ms(100);
}

/*!
 * @brief Wait for a receiver's thread to return, 2 s at most
 *
 * @param[in] call     the receiver's call
 * @param[in] pending  the result the call holds until the receiver returns
 * @returns the receiver's result, or pending
 */
static int receiver_result(struct receive_call *call, int pending)
{
    for (int i = 0; i < 200
            && __atomic_load_n(&call->result, __ATOMIC_ACQUIRE) == pending;
            i++) {
        sleep_ms(10);
    }

    return __atomic_load_n(&call->result, __ATOMIC_ACQUIRE);
}

/*! A connect on its own thread, and its result. */
struct connect_call {
    struct afp_server *server;
    int result;
};

/*!
 * @brief Connect the server's socket again, as a reconnect does
 *
 * @param[in,out] arg  the call, whose result receives the connect's
 * @returns NULL
 */
static void *connect_again(void *arg)
{
    struct connect_call *call = arg;
    __atomic_store_n(&call->result, afp_server_connect(call->server, 0),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief A receive on a connection without a descriptor reads nothing
 *
 * A connect has taken the descriptor and not yet published the next
 * connection's, or a disconnect has taken it: there is no stream to read.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_receive_without_descriptor_reads_nothing(void)
{
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    close(s.server->fd);
    s.server->fd = -1;

    if (afpc_dsi_recv(s.server) != 0) {
        ret = 2;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A frame dropped as a connect replaces the connection leaves the
 *        next connection's stream alone
 *
 * The receiver's wait for the old connection ends once the connect has shut
 * it down, with nothing more from the peer; its pass reads none of the next
 * connection's bytes, whose first reply, which the loop reads, is still
 * served.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_drop_across_a_reconnect_keeps_the_next_stream(void)
{
    struct session s;
    struct listener l;
    struct receive_call call;
    struct connect_call conn;
    struct dsi_call pending;
    struct dsi_header sent;
    pthread_t receiver;
    pthread_t connector;
    char payload[100];
    int next_peer = -1;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (listener_open(&l) != 0) {
        session_close(&s);
        return 2;
    }

    /* The address is the test's, not the server's to free. */
    s.server->address = &l.ai;
    memset(payload, 'p', sizeof(payload));

    /* A reply no request waits for, larger than the buffer, being dropped. */
    if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, 30, 8192) != 0
            || write(s.peer, payload, sizeof(payload))
            != (ssize_t) sizeof(payload)
            || receive_all(s.server) != 0) {
        s.server->address = NULL;
        session_close(&s);
        listener_close(&l);
        return 3;
    }

    call.server = s.server;
    call.started = 0;
    call.result = 1;
    conn.server = s.server;
    conn.result = 1;

    if (pthread_create(&receiver, NULL, receive_when_ready, &call) != 0) {
        s.server->address = NULL;
        session_close(&s);
        listener_close(&l);
        return 4;
    }

    wait_for_receiver(&call);

    if (pthread_create(&connector, NULL, connect_again, &conn) != 0) {
        shutdown(s.peer, SHUT_WR);
        pthread_join(receiver, NULL);
        s.server->address = NULL;
        session_close(&s);
        listener_close(&l);
        return 5;
    }

    pthread_join(connector, NULL);

    /* A receiver that waited before the connect wakes once the connect has
     * shut its descriptor down, and its pass finds no bytes on either
     * connection. */
    if (receiver_result(&call, 1) == 1) {
        ret = 7;
        /* A receiver still in its wait ends at the peer's close. */
        shutdown(s.peer, SHUT_WR);

        if (conn.result == 0 && (next_peer = accept_within(l.fd)) >= 0) {
            close(next_peer);
            next_peer = -1;
        }
    }

    pthread_join(receiver, NULL);
    /* The loop takes this lock before each read: taking it orders the
     * receiver's pass before the loop's next one, as one thread would. */
    afp_lock_server_list();
    afp_unlock_server_list();

    if (ret == 0 && call.result != 0) {
        ret = 8;
    } else if (ret == 0 && conn.result != 0) {
        ret = 9;
    } else if (ret == 0 && (next_peer = accept_within(l.fd)) < 0) {
        ret = 10;
    }

    /* The next connection's first reply, which the loop reads. */
    if (ret == 0) {
        if (ring_ask(s.server, &pending, afpGetVolParms, DSI_REPLY_WAIT,
                     record_reply, &replies) != 0) {
            ret = 11;
        } else if (take_request(next_peer, &sent) != 0
                   || send_frame(next_peer, DSI_REPLY, DSI_DSICommand,
                                 ntohs(sent.requestid), NULL, 0) != 0) {
            ret = 12;
        } else if (afpc_dsi_call_wait(s.server, &pending) != 0
                   || replies != 1) {
            ret = 13;
        }
    }

    /* The removal's end fails a call still waiting. */
    s.server->address = NULL;
    afp_server_remove(s.server);

    if (next_peer >= 0) {
        close(next_peer);
    }

    close(s.peer);
    listener_close(&l);
    return ret;
}

/*!
 * @brief A server is valid from its set-up until its removal
 *
 * Validity does not depend on the list; a server never set up is not valid,
 * and removing one that was never listed says so and leaves it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_server_valid_until_removed(void)
{
    struct session s;
    struct afp_server unset;
    int ret = 0;
    memset(&unset, 0, sizeof(unset));

    if (server_still_valid(&unset) != 0) {
        return 1;
    }

    if (session_open(&s, 4096) != 0) {
        return 2;
    }

    afp_server_hold(s.server);

    if (server_still_valid(s.server) != 1) {
        ret = 3;
    } else if (afp_server_remove(s.server) != -ENOENT) {
        ret = 4;
    } else if (server_still_valid(s.server) != 1) {
        ret = 5;
    }

    afp_server_release(s.server);
    session_close(&s);
    return ret;
}

/*!
 * @brief Wait for the end of a session's connection at the test's end
 *
 * A shutdown does not end an AF_UNIX connection everywhere; the close the
 * loop makes between two passes does.
 *
 * @param[in] peer  the test's end
 * @returns 1 once it reads the end, 0 otherwise
 */
static int peer_ended(int peer)
{
    struct pollfd pfd = { peer, POLLIN, 0 };
    char byte;
    return poll(&pfd, 1, 2000) == 1
           && recv(peer, &byte, 1, MSG_DONTWAIT) == 0;
}

/*!
 * @brief A disconnect ends a server already marked disconnected
 *
 * The request waiting on a server marked disconnected while its descriptor is
 * still open fails, and the descriptor closes.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disconnect_ends_a_disconnected_server(void)
{
    struct session s;
    struct dsi_call waiting;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &waiting, afpGetVolParms, NULL, NULL, &id) != 0) {
        session_close(&s);
        return 2;
    }

    s.server->connect_state = SERVER_STATE_DISCONNECTED;
    loop_disconnect(s.server);

    if (afpc_dsi_call_done(s.server, &waiting) != 1
            || afpc_dsi_call_wait(s.server, &waiting) != -EIO) {
        ret = 3;
    } else if (s.server->fd != -1) {
        ret = 4;
    } else if (!peer_ended(s.peer)) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A disconnect fails a request when the descriptor is gone
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disconnect_fails_a_request_without_descriptor(void)
{
    struct session s;
    struct dsi_call waiting;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &waiting, afpGetVolParms, NULL, NULL, &id) != 0) {
        session_close(&s);
        return 2;
    }

    close(s.server->fd);
    s.server->fd = -1;
    s.server->connect_state = SERVER_STATE_DISCONNECTED;
    loop_disconnect(s.server);

    if (afpc_dsi_call_done(s.server, &waiting) != 1
            || afpc_dsi_call_wait(s.server, &waiting) != -EIO) {
        ret = 3;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A disconnect with no descriptor leaves the server disconnected
 *
 * A connect that closed the descriptor and found no address leaves the
 * connection that way.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disconnect_without_descriptor_ends(void)
{
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    close(s.server->fd);
    s.server->fd = -1;
    loop_disconnect(s.server);

    if (s.server->connect_state != SERVER_STATE_DISCONNECTED) {
        ret = 2;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief End the server's connection on a thread of its own, as the loop does
 *
 * @param[in,out] server  the server
 * @returns NULL
 */
static void *disconnect_server(void *server)
{
    loop_disconnect(server);
    return NULL;
}

/*!
 * @brief Open a session whose server is listed, as a connect lists it
 *
 * The test accepts the connection and plays the server on it.
 *
 * @param[out] s  receives the session
 * @param[in]  l  the listener the server connects to
 * @returns 0, or -1
 */
static int listed_session_open(struct session *s, struct listener *l)
{
    if (listener_open(l) != 0) {
        return -1;
    }

    s->server = afp_server_init(&l->ai);

    if (s->server == NULL || afp_server_connect(s->server, 0) != 0) {
        listener_close(l);
        return -1;
    }

    s->peer = accept_within(l->fd);

    if (s->peer < 0) {
        listener_close(l);
        return -1;
    }

    return 0;
}

/*!
 * @brief Remove a listed session's server, which closes and releases it
 *
 * The removal's end fails the calls a test leaves in the ring; the address is
 * the listener's, not the server's to free.
 *
 * @param[in,out] s  the session
 * @param[in]     l  its listener
 */
static void listed_session_close(struct session *s, struct listener *l)
{
    s->server->address = NULL;
    afp_server_remove(s->server);
    close(s->peer);
    listener_close(l);
}

/*!
 * @brief Wait for another thread to take a server's descriptor
 *
 * Polls for up to 2 s, then gives the taker 50 ms to go on.
 *
 * @param[in] server  the server
 * @returns 1 when the descriptor is taken, 0 when it is not
 */
static int descriptor_taken(struct afp_server *server)
{
    for (int i = 0; i < 200
            && __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE) != -1; i++) {
        sleep_ms(10);
    }

    sleep_ms(50);
    return __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE) == -1;
}

/*!
 * @brief Tell whether a descriptor is still a session's socket pair end
 *
 * A number a close freed and a socket took again is no AF_UNIX socket.
 *
 * @param[in] fd  the descriptor
 * @returns 1 for an AF_UNIX socket, 0 otherwise
 */
static int is_socket_pair_end(int fd)
{
    struct sockaddr_storage addr;
    socklen_t len = sizeof(addr);
    memset(&addr, 0, sizeof(addr));
    return getsockname(fd, (struct sockaddr *) &addr, &len) == 0
           && addr.ss_family == AF_UNIX;
}

/*!
 * @brief Wait up to 2 s for the loop to close a descriptor a disconnect took
 *
 * @param[in] fd  the descriptor
 * @returns 1 once it is closed, 0 while it stays open
 */
static int descriptor_closed(int fd)
{
    for (int i = 0; i < 200 && fcntl(fd, F_GETFD) != -1; i++) {
        sleep_ms(10);
    }

    return fcntl(fd, F_GETFD) == -1;
}

/*!
 * @brief A connect closes the old descriptor only after the frame in flight
 *
 * A sender holds send_mutex while it writes a frame. A connect that takes
 * the descriptor meanwhile waits for the frame before it closes the
 * descriptor and publishes the next connection's, so no frame's tail reaches
 * a descriptor number reused since.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_connect_waits_for_the_frame_in_flight(void)
{
    struct session s;
    struct listener l;
    struct connect_call conn;
    pthread_t connector;
    int old_fd;
    int next_peer = -1;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (listener_open(&l) != 0) {
        session_close(&s);
        return 2;
    }

    /* The address is the test's, not the server's to free. */
    s.server->address = &l.ai;
    old_fd = s.server->fd;
    conn.server = s.server;
    conn.result = 1;
    /* The sender of a frame still being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (pthread_create(&connector, NULL, connect_again, &conn) != 0) {
        pthread_mutex_unlock(&s.server->send_mutex);
        s.server->address = NULL;
        session_close(&s);
        listener_close(&l);
        return 3;
    }

    /* The connect takes the descriptor and waits, the old socket open. */
    if (!descriptor_taken(s.server)) {
        ret = 4;
    } else if (!is_socket_pair_end(old_fd)) {
        ret = 5;
    }

    pthread_mutex_unlock(&s.server->send_mutex);
    pthread_join(connector, NULL);

    if (ret == 0 && conn.result != 0) {
        ret = 6;
    } else if (ret == 0 && (next_peer = accept_within(l.fd)) < 0) {
        ret = 7;
    }

    s.server->address = NULL;
    afp_server_remove(s.server);

    if (next_peer >= 0) {
        close(next_peer);
    }

    close(s.peer);
    listener_close(&l);
    return ret;
}

/*!
 * @brief A disconnect lets the descriptor close only after the frame in flight
 *
 * A sender holds send_mutex while it writes a frame. A disconnect that takes
 * the descriptor meanwhile waits for the frame before the loop closes the
 * descriptor, so no frame's tail reaches a descriptor number reused since.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disconnect_waits_for_the_frame_in_flight(void)
{
    struct session s;
    pthread_t thread;
    int old_fd;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    old_fd = s.server->fd;
    /* The sender of a frame still being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (pthread_create(&thread, NULL, disconnect_server, s.server) != 0) {
        pthread_mutex_unlock(&s.server->send_mutex);
        session_close(&s);
        return 2;
    }

    /* The disconnect takes the descriptor and waits, the old socket open. */
    if (!descriptor_taken(s.server)) {
        ret = 3;
    } else if (!is_socket_pair_end(old_fd)) {
        ret = 4;
    }

    pthread_mutex_unlock(&s.server->send_mutex);
    pthread_join(thread, NULL);

    if (ret == 0 && !descriptor_closed(old_fd)) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A disconnect shuts the write side, after the peer's close too
 *
 * The test keeps a second descriptor of the connection's socket, which the
 * close of the first leaves open. macOS refuses SHUT_RDWR once the peer's
 * close has arrived and leaves the write side open, where a sender waiting
 * for room would not wake.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disconnect_shuts_the_write_side(void)
{
    struct session s;
    struct listener l;
    struct pollfd pfd;
    int kept = -1;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (listener_open(&l) != 0) {
        session_close(&s);
        return 2;
    }

    close(s.server->fd);
    close(s.peer);
    s.peer = -1;
    s.server->fd = socket(AF_INET, SOCK_STREAM, 0);

    if (s.server->fd < 0
            || afp_fake_server_connect_within(s.server->fd, &l.addr) != 0
            || (s.peer = accept_within(l.fd)) < 0) {
        ret = 3;
    } else {
        close(s.peer);
        s.peer = -1;
        /* The peer's close arrives as the end of the stream. */
        pfd.fd = s.server->fd;
        pfd.events = POLLIN;

        if (poll(&pfd, 1, 2000) != 1 || (kept = dup(s.server->fd)) < 0) {
            ret = 4;
        } else {
            loop_disconnect(s.server);

            if (send(kept, "x", 1, 0) != -1 || errno != EPIPE) {
                ret = 5;
            }
        }
    }

    if (kept >= 0) {
        close(kept);
    }

    listener_close(&l);
    session_close(&s);
    return ret;
}

/*!
 * @brief A disconnect keeps errno
 *
 * A caller that sets errno before a removal, as the signature probe does,
 * reads it after.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disconnect_keeps_errno(void)
{
    struct session s;
    int pipe_fds[2];
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (pipe(pipe_fds) != 0) {
        session_close(&s);
        return 2;
    }

    /* A pipe is no socket, so a shutdown of it fails. */
    close(s.server->fd);
    s.server->fd = pipe_fds[0];
    errno = EPROTO;
    loop_disconnect(s.server);

    if (errno != EPROTO) {
        ret = 3;
    }

    close(pipe_fds[1]);
    session_close(&s);
    return ret;
}

/*!
 * @brief The next connection outlives an overtaken disconnect
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_next_connection_outlives_the_disconnect(void)
{
    struct session s;
    struct listener l;
    pthread_t thread;
    int next[2];
    char byte;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, next) != 0) {
        listed_session_close(&s, &l);
        return 2;
    }

    /* The sender of a frame still being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (pthread_create(&thread, NULL, disconnect_server, s.server) != 0) {
        pthread_mutex_unlock(&s.server->send_mutex);
        ret = 3;
        goto out;
    }

    if (!descriptor_taken(s.server)) {
        ret = 4;
    }

    /* The next connection, as afp_server_connect() makes it, with the
     * first bytes of a reply read. */
    afp_server_next_connection_generation(s.server);
    afp_lock_server_list();
    s.server->fd = next[0];
    s.server->connect_state = SERVER_STATE_CONNECTING;
    s.server->data_read = 5;
    afp_unlock_server_list();
    pthread_mutex_unlock(&s.server->send_mutex);

    if (pthread_join(thread, NULL) != 0 && ret == 0) {
        ret = 5;
    }

    if (ret != 0) {
        goto out;
    }

    if (s.server->connect_state != SERVER_STATE_CONNECTING) {
        ret = 6;
    } else if (s.server->fd != next[0]) {
        ret = 7;
    } else if (s.server->data_read != 5) {
        ret = 8;
    } else if (recv(next[1], &byte, 1, MSG_DONTWAIT) != -1) {
        ret = 9;
    }

out:
    listed_session_close(&s, &l);
    close(next[1]);
    return ret;
}

/* A sender's thread: one request, its slot's wait, its results and replies. */
struct sender {
    struct afp_server *server;
    unsigned short wait;
    int sent;     /*!< the send's result, 1 until it returns */
    int result;   /*!< the request's, 1 until it is known */
    int replies;
};

/*!
 * @brief Send one request and wait for its reply, as a sender's thread does
 *
 * @param[in,out] arg  the sender, whose sent, result and replies it fills
 * @returns NULL
 */
static void *send_and_wait(void *arg)
{
    struct sender *s = arg;
    struct dsi_call call;
    int result;
    s->replies = 0;
    result = ring_ask(s->server, &call, afpGetVolParms, s->wait, record_reply,
                      &s->replies);
    /* Stored for a test that polls them while the thread runs. */
    __atomic_store_n(&s->sent, result, __ATOMIC_RELEASE);

    if (result == 0) {
        result = afpc_dsi_call_wait(s->server, &call);
    }

    __atomic_store_n(&s->result, result, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Start a sender's thread
 *
 * @param[out] sender  receives the sender
 * @param[out] thread  receives its thread
 * @param[in]  server  the server it sends to
 * @param[in]  wait    its request's slot wait
 * @returns 0, or -1 when the thread does not start
 */
static int start_sender(struct sender *sender, pthread_t *thread,
                        struct afp_server *server, unsigned short wait)
{
    sender->server = server;
    sender->wait = wait;
    sender->sent = 1;
    sender->result = 1;
    sender->replies = 0;
    return pthread_create(thread, NULL, send_and_wait, sender) == 0 ? 0 : -1;
}

/*!
 * @brief A request held at the wire lock through a reconnect fails unsent
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_request_of_a_replaced_connection_fails_unsent(void)
{
    struct session s;
    struct sender sender;
    pthread_t thread;
    unsigned short last;
    char byte;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    last = s.server->lastrequestid;
    /* Another sender's frame is being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (start_sender(&sender, &thread, s.server, DSI_REPLY_WAIT) != 0) {
        pthread_mutex_unlock(&s.server->send_mutex);
        session_close(&s);
        return 2;
    }

    ring_await_reserved(s.server, 1);
    /* A reconnect has made the next connection meanwhile. */
    afp_server_next_connection_generation(s.server);
    pthread_mutex_unlock(&s.server->send_mutex);

    while (__atomic_load_n(&sender.sent, __ATOMIC_ACQUIRE) == 1) {
        sleep_ms(1);
    }

    /* An end frees a sender whose frame left on the next connection. */
    if (sender.sent == 0) {
        afpc_dsi_end_ring(s.server,
                          afp_server_connection_generation(s.server), -EIO);
    }

    pthread_join(thread, NULL);

    if (sender.sent != AFP_NEVER_LEFT || sender.result != AFP_NEVER_LEFT) {
        ret = 3;
    } else if (ring_reserved(s.server) != 0 || ring_out(s.server) != 0
               || s.server->lastrequestid != last) {
        ret = 4;
    } else if (recv(s.peer, &byte, 1, MSG_DONTWAIT) != -1) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A removal fails a waiting request with EIO and wakes it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_removal_fails_a_waiting_request(void)
{
    struct session s;
    struct listener l;
    struct sender sender;
    struct dsi_header sent;
    pthread_t thread;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    if (start_sender(&sender, &thread, s.server, DSI_REPLY_WAIT) != 0) {
        listed_session_close(&s, &l);
        return 2;
    }

    if (take_request(s.peer, &sent) != 0) {
        ret = 3;
    }

    afp_server_hold(s.server);

    if (afp_server_remove(s.server) != 0 && ret == 0) {
        ret = 4;
    }

    /* The removal's end wakes the sender, whose wait has no timer. */
    if (pthread_join(thread, NULL) != 0 && ret == 0) {
        ret = 5;
    }

    if (ret != 0) {
        goto out;
    }

    if (sender.sent != 0 || sender.result != -EIO) {
        ret = 6;
    } else if (ring_out(s.server) != 0) {
        ret = 7;
    }

out:
    s.server->address = NULL;
    afp_server_release(s.server);
    close(s.peer);
    listener_close(&l);
    return ret;
}

/*!
 * @brief A logout sent without a wait takes a slot, which its reply frees
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_logout_without_a_wait_takes_a_slot(void)
{
    struct session s;
    struct listener l;
    struct dsi_watch watch;
    struct dsi_header sent;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    if (afp_logout(s.server) != 0) {
        ret = 2;
    } else if (take_request(s.peer, &sent) != 0) {
        ret = 3;
    }

    afpc_dsi_watch(s.server, &watch);

    if (ret == 0 && (ring_out(s.server) != 1 || !watch.head || watch.called
                     || watch.command != afpLogout
                     || watch.requestid != ntohs(sent.requestid)
                     || watch.seconds != DSI_REPLY_WAIT)) {
        ret = 4;
    } else if (ret == 0
               && send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                              ntohs(sent.requestid), 0) != 0) {
        ret = 5;
    }

    /* The loop reads the reply, which frees the slot. */
    if (ret == 0) {
        ring_await_out(s.server, 0);
    }

    listed_session_close(&s, &l);
    return ret;
}

/*!
 * @brief A write to a connection the server has closed fails
 *
 * It raises no SIGPIPE, in a process that keeps the signal's default too,
 * and leaves the connection to the loop, which ends it when it reads the
 * close.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_write_to_closed_connection_fails(void)
{
    struct session s;
    struct dsi_header header;
    int rc;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    close(s.peer);
    s.peer = -1;
    afpc_dsi_setup_header(s.server, &header, DSI_DSITickle);
    signal(SIGPIPE, SIG_DFL);
    rc = afpc_dsi_send_no_reply(s.server, (char *) &header, sizeof(header),
                                DSI_DSITickle);
    signal(SIGPIPE, SIG_IGN);

    if (rc != AFP_NEVER_LEFT) {
        ret = 2;
    } else if (s.server->connect_state != SERVER_STATE_CONNECTED) {
        ret = 3;
    } else if (receive_all(s.server) != -1) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A second reply to an answered request is dropped
 *
 * Its handler runs once. An unanswered request ahead keeps the answered
 * one's slot in the ring.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_second_reply_is_dropped(void)
{
    struct session s;
    struct dsi_call ahead;
    struct dsi_call pending;
    unsigned short ahead_id = 0;
    unsigned short id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &ahead, afpGetVolParms, NULL, NULL, &ahead_id) != 0
            || ask(&s, &pending, afpGetVolParms, &replies, record_reply, &id)
            != 0) {
        ret = 2;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, NULL, 0)
               != 0) {
        ret = 3;
    } else if (receive_all(s.server) != 0) {
        ret = 4;
    } else if (replies != 1 || afpc_dsi_call_done(s.server, &pending) != 1) {
        ret = 5;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, NULL, 0)
               != 0) {
        ret = 6;
    } else if (receive_all(s.server) != 0) {
        ret = 7;
    } else if (replies != 1 || s.server->stats.runt_packets != 1) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A reply answers the request of its own connection
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reply_answers_its_connection(void)
{
    struct session s;
    struct dsi_call older;
    struct dsi_call current;
    unsigned short older_id = 0;
    unsigned short current_id = 0;
    int older_replies = 0;
    int current_replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    /* Without a replay cache, the next connection restarts the IDs. */
    if (ask(&s, &older, afpGetVolParms, &older_replies, record_reply,
            &older_id) != 0) {
        ret = 2;
    } else if (afpc_dsi_next_generation(s.server) == 0
               || ask(&s, &current, afpGetVolParms, &current_replies,
                      record_reply, &current_id) != 0
               || current_id != older_id || ring_tail(s.server) != 2) {
        ret = 3;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, current_id,
                          NULL, 0) != 0) {
        ret = 4;
    } else if (receive_all(s.server) != 0) {
        ret = 5;
    } else if (current_replies != 1
               || afpc_dsi_call_done(s.server, &current) != 1) {
        ret = 6;
    } else if (older_replies != 0
               || afpc_dsi_call_done(s.server, &older) != 0) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A reply of another DSI command answers no request
 *
 * A tickle flagged as a reply with a pending request's ID would complete
 * the request without its parser.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reply_of_another_command_is_dropped(void)
{
    struct session s;
    struct dsi_call pending;
    unsigned short id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &pending, afpGetUserInfo, &replies, record_reply, &id) != 0) {
        ret = 2;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSITickle, id, NULL, 0)
               != 0) {
        ret = 3;
    } else if (receive_all(s.server) != 0) {
        ret = 4;
    } else if (replies != 0 || afpc_dsi_call_done(s.server, &pending) != 0) {
        ret = 5;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, NULL, 0)
               != 0) {
        ret = 6;
    } else if (receive_all(s.server) != 0) {
        ret = 7;
    } else if (replies != 1 || afpc_dsi_call_done(s.server, &pending) != 1) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Accept one connection and close it unanswered
 *
 * @param[in] listener  the listener
 * @returns NULL
 */
static void *accept_and_close(void *listener)
{
    int fd = accept_within(*(int *) listener);

    if (fd >= 0) {
        close(fd);
    }

    return NULL;
}

/*!
 * @brief Open a listener whose server closes its one connection unanswered,
 *        and a server to connect to it
 *
 * A connect that fails before it connects leaves the acceptor waiting, so a
 * test joins it only after a connect that reached it.
 *
 * @param[out] l         receives the listener
 * @param[out] acceptor  receives the accepting thread
 * @param[out] server    receives the server
 * @returns 0, or -1
 */
static int cut_off_open(struct listener *l, pthread_t *acceptor,
                        struct afp_server **server)
{
    if (listener_open(l) != 0) {
        return -1;
    }

    *server = afp_server_init(&l->ai);

    if (*server == NULL) {
        listener_close(l);
        return -1;
    }

    if (pthread_create(acceptor, NULL, accept_and_close, &l->fd) != 0) {
        (*server)->address = NULL;
        afp_server_release(*server);
        listener_close(l);
        return -1;
    }

    return 0;
}

/*!
 * @brief A connect whose status read is cut off returns -EIO
 *
 * The connect fails with the read's errno before it lists the server.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_cut_off_status_read_fails_the_connect(void)
{
    struct listener l;
    struct afp_server *server;
    pthread_t acceptor;
    int ret = 0;

    if (cut_off_open(&l, &acceptor, &server) != 0) {
        return 1;
    }

    if (afp_server_connect(server, 1) != -EIO || errno != EIO) {
        return 2;
    }

    if (pthread_join(acceptor, NULL) != 0) {
        return 3;
    }

    if (find_server_by_pointer(server) != NULL) {
        ret = 4;
    }

    /* The address is the test's, not the server's to free. */
    server->address = NULL;
    afp_server_release(server);
    listener_close(&l);
    return ret;
}

/*!
 * @brief A connect of a removed server is refused and lists nothing
 *
 * A connect without the status lists the server, and a reference holds it
 * across its removal; the next connect leaves it removed.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_connect_of_a_removed_server_is_refused(void)
{
    struct listener l;
    struct afp_server *server;
    pthread_t acceptor;
    int peer;
    int ret = 0;

    if (cut_off_open(&l, &acceptor, &server) != 0) {
        return 1;
    }

    if (afp_server_connect(server, 1) != -EIO) {
        return 2;
    }

    if (pthread_join(acceptor, NULL) != 0) {
        return 3;
    }

    if (afp_server_connect(server, 0) != 0) {
        return 4;
    }

    peer = accept_within(l.fd);
    afp_server_hold(server);

    if (peer < 0) {
        ret = 5;
    } else if (afp_server_remove(server) != 0) {
        ret = 6;
    } else if (afp_server_connect(server, 0) != -ENOENT) {
        ret = 7;
    } else if (server_still_valid(server) != 0) {
        ret = 8;
    } else if (find_server_by_pointer(server) != NULL) {
        ret = 9;
    }

    server->address = NULL;
    afp_server_release(server);
    listener_close(&l);

    if (peer >= 0) {
        close(peer);
    }

    return ret;
}

/*!
 * @brief A no-wait request to a disconnected server fails without a reconnect
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_no_wait_request_never_reconnects(void)
{
    struct session s;
    struct dsi_call waiting;
    struct dsi_header header;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &waiting, afpGetVolParms, NULL, NULL, &id) != 0) {
        session_close(&s);
        return 2;
    }

    s.server->connect_state = SERVER_STATE_DISCONNECTED;
    afpc_dsi_setup_header(s.server, &header, DSI_DSITickle);

    if (afpc_dsi_send_no_reply(s.server, (char *) &header, sizeof(header),
                               DSI_DSITickle) != AFP_NEVER_LEFT) {
        ret = 3;
    } else if (afpc_dsi_call_done(s.server, &waiting) != 0
               || ring_out(s.server) != 1) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A disconnect keeps an answered request's result
 *
 * The requests still waiting fail.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disconnect_keeps_an_answered_result(void)
{
    struct session s;
    struct dsi_call answered;
    struct dsi_call waiting;
    struct dsi_header reply;
    unsigned int generation;
    unsigned short answered_id = 0;
    unsigned short waiting_id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    generation = afp_server_connection_generation(s.server);

    if (ask(&s, &answered, afpGetVolParms, NULL, NULL, &answered_id) != 0
            || ask(&s, &waiting, afpGetVolParms, NULL, NULL, &waiting_id)
            != 0) {
        ret = 2;
        goto out;
    }

    reply = dsi_header_of(DSI_REPLY, DSI_DSICommand, answered_id, 0);
    reply.return_code.error_code = (int) htonl(42);

    if (write(s.peer, &reply, sizeof(reply)) != (ssize_t) sizeof(reply)
            || receive_all(s.server) != 0) {
        ret = 3;
        goto out;
    }

    if (afpc_dsi_end_ring(s.server, generation, -EIO) != 1) {
        ret = 4;
        goto out;
    }

    if (afpc_dsi_call_wait(s.server, &answered) != 42) {
        ret = 5;
        goto out;
    }

    if (afpc_dsi_call_wait(s.server, &waiting) != -EIO) {
        ret = 6;
        goto out;
    }

    if (afpc_dsi_end_ring(s.server, generation, ETIMEDOUT) != 0) {
        ret = 7;
    } else if (afpc_dsi_call_wait(s.server, &answered) != 42) {
        ret = 8;
    } else if (afpc_dsi_call_wait(s.server, &waiting) != -EIO) {
        ret = 9;
    } else if (ring_out(s.server) != 0) {
        ret = 10;
    }

out:
    session_close(&s);
    return ret;
}

/*!
 * @brief A disconnect of a replaced connection spares the next one's request
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disconnect_leaves_the_next_connection_waiting(void)
{
    struct session s;
    struct dsi_call next;
    unsigned int ended;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    ended = afp_server_connection_generation(s.server);
    afp_server_next_connection_generation(s.server);

    if (ask(&s, &next, afpGetVolParms, NULL, NULL, &id) != 0) {
        session_close(&s);
        return 2;
    }

    afpc_dsi_end_ring(s.server, ended, -EIO);

    if (afpc_dsi_call_done(s.server, &next) != 0) {
        ret = 3;
    }

    afpc_dsi_end_ring(s.server, afp_server_connection_generation(s.server),
                      -EIO);

    if (ret == 0 && (afpc_dsi_call_done(s.server, &next) != 1
                     || afpc_dsi_call_wait(s.server, &next) != -EIO)) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/* A session's open on its own thread, and its result. */
struct opener {
    struct afp_server *server;
    int result; /*!< 1 until the open returns */
};

/*!
 * @brief Open a DSI session, as a connect does
 *
 * @param[in,out] arg  the opener, whose result receives the open's
 * @returns NULL
 */
static void *open_session(void *arg)
{
    struct opener *o = arg;
    __atomic_store_n(&o->result, afpc_dsi_opensession(o->server),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Open a session's DSI session, answered by the test as the server
 *
 * The reply names a quantum of 128 KiB.
 *
 * @param[in] s        the session
 * @param[in] error    the reply's result
 * @param[in] options  1 for a reply with the replay cache's option
 * @param[in] cache    the replay cache's size
 * @returns the open's result, or 1 when the request does not come, or the
 *          reply does not end the open, in 10 s
 */
static int open_with_cache(const struct session *s, uint32_t error,
                           int options, uint32_t cache)
{
    struct opener opener = { s->server, 1 };
    struct pollfd asked = { .fd = s->peer, .events = POLLIN };
    struct dsi_header head;
    unsigned char body[12];
    uint32_t value;
    pthread_t thread;
    size_t len = options ? 12 : 6;
    int rc = 0;

    if (pthread_create(&thread, NULL, open_session, &opener) != 0) {
        return 1;
    }

    body[0] = 0;
    body[1] = 4;
    value = htonl(131072);
    memcpy(body + 2, &value, sizeof(value));
    body[6] = kServerReplayCacheSize;
    body[7] = 4;
    value = htonl(cache);
    memcpy(body + 8, &value, sizeof(value));

    if (poll(&asked, 1, 10000) != 1 || take_request(s->peer, &head) != 0) {
        rc = 1;
    } else {
        head = dsi_header_of(DSI_REPLY, DSI_DSIOpenSession,
                             ntohs(head.requestid), (uint32_t) len);
        head.return_code.error_code = (int) htonl(error);

        if (write(s->peer, &head, sizeof(head)) != (ssize_t) sizeof(head)
                || write(s->peer, body, len) != (ssize_t) len
                || receive_all(s->server) != 0) {
            rc = 1;
        }
    }

    for (int ms = 0; rc == 0 && ms < 10000
            && __atomic_load_n(&opener.result, __ATOMIC_ACQUIRE) == 1; ms++) {
        sleep_ms(1);
    }

    /* An open the reply did not answer waits until the end fails it. */
    if (rc != 0 || __atomic_load_n(&opener.result, __ATOMIC_ACQUIRE) == 1) {
        rc = 1;
        loop_disconnect(s->server);
    }

    pthread_join(thread, NULL);
    return rc != 0 ? rc : opener.result;
}

/*!
 * @brief A busy refusal of a session's open leaves the quantum alone
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_busy_open_keeps_the_quantum(void)
{
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (open_with_cache(&s, DSIERR_SERVBUSY, 1, 2) != (int) DSIERR_SERVBUSY) {
        ret = 2;
    } else if (s.server->quantum != 65536) {
        ret = 3;
    } else if (ring_length(s.server) != DSI_RING_MAX) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Mark a listed session's server connected, as its login does
 *
 * @param[in,out] server  the server
 */
static void mark_connected(struct afp_server *server)
{
    afp_lock_server_list();
    __atomic_store_n(&server->connect_state, SERVER_STATE_CONNECTED,
                     __ATOMIC_RELEASE);
    afp_unlock_server_list();
}

/*!
 * @brief Tell whether one time is later than another
 *
 * @param[in] a  the time tested
 * @param[in] b  the time it is tested against
 * @returns 1 when a is later than b, 0 otherwise
 */
static int later_than(const struct timespec *a, const struct timespec *b)
{
    return a->tv_sec > b->tv_sec
           || (a->tv_sec == b->tv_sec && a->tv_nsec > b->tv_nsec);
}

/*!
 * @brief Give the milliseconds between two readings of a clock
 *
 * @param[in] from  the earlier reading
 * @param[in] to    the later one
 * @returns the milliseconds from the one to the other
 */
static long elapsed_ms(const struct timespec *from, const struct timespec *to)
{
    return (long)(to->tv_sec - from->tv_sec) * 1000L
           + (to->tv_nsec - from->tv_nsec) / 1000000L;
}

/*!
 * @brief Wait until CLOCK_MONOTONIC has passed a time
 *
 * @param[in] t  the time
 */
static void await_time_after(const struct timespec *t)
{
    struct timespec now;

    do {
        sleep_ms(1);
        clock_gettime(CLOCK_MONOTONIC, &now);
    } while (!later_than(&now, t));
}

/*!
 * @brief Wait until a connection's deadline has passed on CLOCK_MONOTONIC
 *
 * @param[in] server  the server, whose ring derives a deadline
 * @returns 0 once it has passed, or -1 when the ring derives none
 */
static int await_deadline(struct afp_server *server)
{
    struct dsi_watch watch;
    afpc_dsi_watch(server, &watch);

    if (!watch.due) {
        return -1;
    }

    await_time_after(&watch.deadline);
    return 0;
}

/*!
 * @brief An answer in its socket as its wait runs out is the result
 *
 * A pass serves every ready descriptor before it walks the connections.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_answer_as_the_wait_expires_is_the_result(void)
{
    struct session s1;
    struct session s2;
    struct listener l1;
    struct listener l2;
    struct loop_hold x;
    struct loop_hold y;
    struct dsi_call head;
    struct dsi_call call_x;
    struct dsi_call call_y;
    struct dsi_header sent;
    struct dsi_header answer;
    struct pollfd ready[2];
    unsigned short head_id = 0;
    unsigned short x_id = 0;
    unsigned short y_id = 0;
    int sent_head = 0;
    int sent_x = 0;
    int sent_y = 0;
    int replies = 0;
    int ret = 0;

    if (listed_session_open(&s1, &l1) != 0) {
        return 1;
    }

    /* Connected second, it leads the server list. */
    if (listed_session_open(&s2, &l2) != 0) {
        listed_session_close(&s1, &l1);
        return 2;
    }

    memset(&x, 0, sizeof(x));
    memset(&y, 0, sizeof(y));
    pthread_mutex_init(&x.lock, NULL);
    pthread_cond_init(&x.cond, NULL);
    pthread_mutex_init(&y.lock, NULL);
    pthread_cond_init(&y.cond, NULL);
    mark_connected(s1.server);
    mark_connected(s2.server);
    forget_log();
    sent_head = ring_ask(s1.server, &head, afpGetVolParms, DSI_REPLY_WAIT,
                         record_reply, &replies) == 0;

    if (!sent_head || take_request(s1.peer, &sent) != 0) {
        ret = 3;
        goto out;
    }

    head_id = ntohs(sent.requestid);
    sent_x = ring_ask(s2.server, &call_x, afpGetVolParms, DSI_REPLY_WAIT,
                      hold_the_loop, &x) == 0;

    if (!sent_x || take_request(s2.peer, &sent) != 0) {
        ret = 4;
        goto out;
    }

    x_id = ntohs(sent.requestid);
    sent_y = ring_ask(s2.server, &call_y, afpGetVolParms, DSI_REPLY_WAIT,
                      hold_the_loop, &y) == 0;

    if (!sent_y || take_request(s2.peer, &sent) != 0) {
        ret = 5;
        goto out;
    }

    y_id = ntohs(sent.requestid);

    /* The loop holds in the first handler while both answers arrive. */
    if (send_header(s2.peer, DSI_REPLY, DSI_DSICommand, x_id, 0) != 0
            || await_held_loop(&x) != 0) {
        ret = 6;
        goto out;
    }

    answer = dsi_header_of(DSI_REPLY, DSI_DSICommand, head_id, 0);
    answer.return_code.error_code = (int) htonl(42);
    ready[0].fd = s1.server->fd;
    ready[0].events = POLLIN;
    ready[1].fd = s2.server->fd;
    ready[1].events = POLLIN;

    if (write(s1.peer, &answer, sizeof(answer)) != (ssize_t) sizeof(answer)
            || send_header(s2.peer, DSI_REPLY, DSI_DSICommand, y_id, 0) != 0
            || poll(&ready[0], 1, -1) != 1 || poll(&ready[1], 1, -1) != 1) {
        ret = 7;
        goto out;
    }

    /* The next pass finds both sockets ready and holds in the second
     * handler, as the second server leads the list, past the head's wait. */
    release_loop(&x);

    if (await_held_loop(&y) != 0) {
        ret = 8;
        goto out;
    }

    /* The head falls due only inside the pass that has its answer. */
    ring_backdate(s1.server, DSI_REPLY_WAIT);

    if (await_deadline(s1.server) != 0) {
        ret = 9;
    }

    release_loop(&y);

    if (ret == 0 && (afpc_dsi_call_wait(s1.server, &head) != 42
                     || replies != 1)) {
        ret = 10;
    } else if (ret == 0
               && (__atomic_load_n(&s1.server->connect_state,
                                   __ATOMIC_ACQUIRE)
                   != SERVER_STATE_CONNECTED
                   || unanswered_lines(NULL, 0) != 0)) {
        ret = 11;
    } else if (ret == 0 && (afpc_dsi_call_wait(s2.server, &call_x) != 0
                            || afpc_dsi_call_wait(s2.server, &call_y) != 0)) {
        ret = 12;
    }

out:
    /* A step that failed leaves no handler holding the loop, and no call of
     * this frame in a ring: the ends fail those not being received. */
    release_loop(&x);
    release_loop(&y);
    loop_disconnect(s1.server);
    loop_disconnect(s2.server);

    if (sent_head) {
        afpc_dsi_call_wait(s1.server, &head);
    }

    if (sent_x) {
        afpc_dsi_call_wait(s2.server, &call_x);
    }

    if (sent_y) {
        afpc_dsi_call_wait(s2.server, &call_y);
    }

    listed_session_close(&s2, &l2);
    listed_session_close(&s1, &l1);
    pthread_cond_destroy(&y.cond);
    pthread_mutex_destroy(&y.lock);
    pthread_cond_destroy(&x.cond);
    pthread_mutex_destroy(&x.lock);
    return ret;
}

/*! A reply whose handler holds its request until the case lets it go. */
struct held_reply {
    int running; /*!< 1 while the handler holds the request */
    int release; /*!< set by the case to let the handler go */
};

/*!
 * @brief Handle a reply until the case lets the handler go, 10 s at most
 *
 * @param[in]     server  unused
 * @param[in]     buf     unused
 * @param[in]     size    unused
 * @param[in,out] other   the held reply
 * @returns 0
 */
static int handle_until_released(struct afp_server *server, char *buf,
                                 unsigned int size, void *other)
{
    struct held_reply *reply = other;
    (void) server;
    (void) buf;
    (void) size;
    __atomic_store_n(&reply->running, 1, __ATOMIC_RELEASE);

    for (int i = 0; i < 1000
            && !__atomic_load_n(&reply->release, __ATOMIC_ACQUIRE); i++) {
        sleep_ms(10);
    }

    __atomic_store_n(&reply->running, 0, __ATOMIC_RELEASE);
    return 0;
}

/*! A sender whose reply's handler the case holds, and the send's result. */
struct held_sender {
    struct afp_server *server;
    struct held_reply *reply;
    int result;
};

/*!
 * @brief Send a request whose reply's handler the case holds
 *
 * @param[in,out] arg  the held sender, whose result receives the send's
 * @returns NULL
 */
static void *send_and_be_held(void *arg)
{
    struct held_sender *s = arg;
    struct dsi_header header;
    afpc_dsi_setup_header(s->server, &header, DSI_DSICommand);
    __atomic_store_n(&s->result,
                     afpc_dsi_send_with_reply(s->server, (char *) &header,
                                              sizeof(header), afpGetVolParms,
                                              s->reply, handle_until_released,
                                              NULL),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief An end leaves a request whose reply's handler runs to its receiver
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_failed_request_waits_for_its_receiver(void)
{
    struct session s;
    struct held_reply reply = { 0, 0 };
    struct held_sender held;
    struct receive_call call;
    struct dsi_header sent;
    pthread_t sender;
    pthread_t receiver;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    held.server = s.server;
    held.reply = &reply;
    held.result = 1;

    if (pthread_create(&sender, NULL, send_and_be_held, &held) != 0) {
        session_close(&s);
        return 2;
    }

    if (read(s.peer, &sent, sizeof(sent)) != (ssize_t) sizeof(sent)
            || send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                           ntohs(sent.requestid), 0) != 0) {
        ret = 3;
        goto out;
    }

    call.server = s.server;
    call.started = 0;
    call.result = 1;

    if (pthread_create(&receiver, NULL, receive_when_ready, &call) != 0) {
        ret = 4;
        goto out;
    }

    /* The receiver holds the request in the reply's handler. */
    for (int i = 0; i < 200
            && !__atomic_load_n(&reply.running, __ATOMIC_ACQUIRE); i++) {
        sleep_ms(10);
    }

    if (!__atomic_load_n(&reply.running, __ATOMIC_ACQUIRE)) {
        ret = 5;
    }

    afpc_dsi_end_ring(s.server, afp_server_connection_generation(s.server),
                      -EIO);
    sleep_ms(200);

    if (ret == 0 && __atomic_load_n(&held.result, __ATOMIC_ACQUIRE) != 1) {
        ret = 6;
    }

    __atomic_store_n(&reply.release, 1, __ATOMIC_RELEASE);
    pthread_join(receiver, NULL);
out:

    if (ret == 3) {
        afpc_dsi_end_ring(s.server,
                          afp_server_connection_generation(s.server), -EIO);
    }

    pthread_join(sender, NULL);

    if (ret == 0 && held.result != 0) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Limit a socket's reads to 10 s, so a missing frame fails the case
 *
 * @param[in] fd  the socket
 * @returns 0, or -1
 */
static int limit_reads(int fd)
{
    struct timeval limit = { 10, 0 };
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
}

/*! A slow handler's state: whether it runs, and whether it has run. */
struct slow_reply {
    int running;
    int handled;
};

/*!
 * @brief Handle a reply for 3 s
 *
 * @param[in]     server  unused
 * @param[in]     buf     unused
 * @param[in]     size    unused
 * @param[in,out] other   the slow reply
 * @returns 0
 */
static int handle_slowly(struct afp_server *server, char *buf,
                         unsigned int size, void *other)
{
    struct slow_reply *reply = other;
    (void) server;
    (void) buf;
    (void) size;
    __atomic_store_n(&reply->running, 1, __ATOMIC_RELEASE);
    sleep_ms(3000);
    reply->handled = 1;
    __atomic_store_n(&reply->running, 0, __ATOMIC_RELEASE);
    return 0;
}

/*! A sender whose reply the receiver handles slowly, and what it saw. */
struct slow_sender {
    struct afp_server *server;
    struct slow_reply *reply;
    int result;
    int running_at_return;
};

/*!
 * @brief Send a request whose reply's handler takes 3 s
 *
 * @param[in,out] arg  the slow sender, which receives the send's result and
 *                     whether the handler still ran when it returned
 * @returns NULL
 */
static void *send_slowly_answered(void *arg)
{
    struct slow_sender *s = arg;
    struct dsi_header header;
    afpc_dsi_setup_header(s->server, &header, DSI_DSICommand);
    s->result = afpc_dsi_send_with_reply(s->server, (char *) &header,
                                         sizeof(header), afpGetVolParms,
                                         s->reply, handle_slowly, NULL);
    s->running_at_return = __atomic_load_n(&s->reply->running,
                                           __ATOMIC_ACQUIRE);
    return NULL;
}

/*!
 * @brief A reply whose handler runs long is the send's result
 *
 * The receiver holds the request's slot while the handler runs.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_slow_handler_is_the_result(void)
{
    struct session s;
    struct slow_reply reply = { 0, 0 };
    struct slow_sender sender;
    struct receive_call call;
    struct dsi_header sent;
    pthread_t sending;
    pthread_t receiving;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    sender.server = s.server;
    sender.reply = &reply;
    sender.result = 1;
    sender.running_at_return = 1;

    if (limit_reads(s.peer) != 0
            || pthread_create(&sending, NULL, send_slowly_answered,
                              &sender) != 0) {
        session_close(&s);
        return 2;
    }

    call.server = s.server;
    call.started = 0;
    call.result = 1;

    if (recv(s.peer, &sent, sizeof(sent), MSG_WAITALL)
            != (ssize_t) sizeof(sent)) {
        ret = 3;
    } else if (pthread_create(&receiving, NULL, receive_when_ready,
                              &call) != 0) {
        ret = 4;
    } else {
        /* The receiver waits for the socket when the reply comes. */
        wait_for_receiver(&call);

        if (send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                        ntohs(sent.requestid), 0) != 0) {
            shutdown(s.peer, SHUT_RDWR);
            ret = 3;
        }

        pthread_join(receiving, NULL);
    }

    pthread_join(sending, NULL);

    if (ret == 0 && call.result != 0) {
        ret = 5;
    } else if (ret == 0 && sender.running_at_return != 0) {
        ret = 6;
    } else if (ret == 0 && (sender.result != 0 || reply.handled != 1)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Wait until a number of lines have named an unanswered request
 *
 * @param[in] count  the lines to wait for
 */
static void await_unanswered_lines(unsigned int count)
{
    while (unanswered_lines(NULL, 0) < count) {
        sleep_ms(1);
    }
}

/*!
 * @brief A request without an answer ends its connection at its wait
 *
 * A frame that cannot be written fails unsent; its slot stays for the end.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unanswered_request_fails(void)
{
    struct session s;
    struct listener l;
    struct dsi_call head;
    struct dsi_call behind[2];
    struct dsi_watch watch;
    struct dsi_header sent;
    struct timespec asked_at;
    struct timespec expired_at;
    char line[256] = "";
    char expected[256];
    unsigned short head_id;
    int sent_calls = 0;
    int rc;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    snprintf(s.server->server_name_printable,
             sizeof(s.server->server_name_printable), "ring");
    mark_connected(s.server);
    forget_log();
    clock_gettime(CLOCK_MONOTONIC, &asked_at);

    if (ring_ask(s.server, &head, afpGetVolParms, DSI_REPLY_WAIT, NULL,
                 NULL) != 0
            || take_request(s.peer, &sent) != 0) {
        listed_session_close(&s, &l);
        return 2;
    }

    head_id = ntohs(sent.requestid);

    while (sent_calls < 2
            && ring_ask(s.server, &behind[sent_calls], afpGetVolParms,
                        DSI_NO_LIMIT, NULL, NULL) == 0) {
        sent_calls++;
    }

    /* The head falls due a second after its send, once both are behind it. */
    ring_backdate(s.server, DSI_REPLY_WAIT - 1);
    signal_main_thread();

    /* The loop's walk ends the connection at the head's wait; the requests
     * behind it fail with it, whatever their own. */
    if (sent_calls != 2) {
        ret = 3;
    } else if (afpc_dsi_call_wait(s.server, &head) != ETIMEDOUT) {
        ret = 4;
    } else if (clock_gettime(CLOCK_MONOTONIC, &expired_at) == 0
               && elapsed_ms(&asked_at, &expired_at) >= 20000) {
        printf("# the head's expiry took %ld ms\n",
               elapsed_ms(&asked_at, &expired_at));
        ret = 4;
    } else if (afpc_dsi_call_wait(s.server, &behind[0]) != ETIMEDOUT
               || afpc_dsi_call_wait(s.server, &behind[1]) != ETIMEDOUT) {
        ret = 4;
    }

    if (ret == 0) {
        ring_await_disconnected(s.server);
        await_unanswered_lines(1);
        snprintf(expected, sizeof(expected),
                 "Server 'ring': request %u (%s) unanswered for 120 s; "
                 "the connection ends", (unsigned int) head_id,
                 afp_get_command_name(afpGetVolParms));

        if (ring_out(s.server) != 0 || unanswered_lines(line, sizeof(line)) != 1
                || strcmp(line, expected) != 0) {
            printf("# expected \"%s\", logged %u lines, the last \"%s\"\n",
                   expected, unanswered_lines(NULL, 0), line);
            ret = 5;
        }
    }

    /* The removal's end fails the calls of a step that failed. */
    listed_session_close(&s, &l);

    if (ret != 0) {
        return ret;
    }

    if (session_open(&s, 4096) != 0) {
        return 6;
    }

    close(s.peer);
    s.peer = -1;
    rc = ring_ask(s.server, &head, afpGetVolParms, DSI_REPLY_WAIT, NULL, NULL);
    afpc_dsi_watch(s.server, &watch);

    if (rc != AFP_NEVER_LEFT || head.done != 1
            || head.result != AFP_NEVER_LEFT) {
        ret = 7;
    } else if (ring_out(s.server) != 1 || !watch.head || watch.called) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A request with no limit at the ring's head takes a late reply
 *
 * The deadline reads the head alone: the 1 s request behind it holds none.
 * The witness's 1 s expiry marks a walk of the first server past that wait.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unlimited_wait_is_answered(void)
{
    struct session s;
    struct session other;
    struct listener l;
    struct listener other_l;
    struct dsi_call copy;
    struct dsi_call behind;
    struct dsi_call witness;
    struct dsi_watch watch;
    struct dsi_header sent;
    unsigned short copy_id = 0;
    unsigned short behind_id = 0;
    int sent_calls = 0;
    int replies = 0;
    int ret = 0;

    /* Connected first, the witness is walked after the first server. */
    if (listed_session_open(&other, &other_l) != 0) {
        return 1;
    }

    if (listed_session_open(&s, &l) != 0) {
        listed_session_close(&other, &other_l);
        return 2;
    }

    mark_connected(s.server);
    mark_connected(other.server);

    if (ring_ask(s.server, &copy, afpCopyFile, DSI_NO_LIMIT, record_reply,
                 &replies) != 0 || take_request(s.peer, &sent) != 0) {
        ret = 3;
        goto out;
    }

    sent_calls = 1;
    copy_id = ntohs(sent.requestid);

    if (ring_ask(s.server, &behind, afpGetVolParms, 1, record_reply,
                 &replies) != 0 || take_request(s.peer, &sent) != 0) {
        ret = 4;
        goto out;
    }

    sent_calls = 2;
    behind_id = ntohs(sent.requestid);
    afpc_dsi_watch(s.server, &watch);

    if (!watch.head || watch.requestid != copy_id || watch.seconds != 0
            || watch.due) {
        ret = 5;
        goto out;
    }

    if (ring_ask(other.server, &witness, afpGetVolParms, 1, NULL, NULL) != 0) {
        ret = 6;
        goto out;
    }

    if (afpc_dsi_call_wait(other.server, &witness) != ETIMEDOUT) {
        ret = 7;
    } else if (__atomic_load_n(&s.server->connect_state, __ATOMIC_ACQUIRE)
               != SERVER_STATE_CONNECTED
               || afpc_dsi_call_done(s.server, &copy) != 0
               || afpc_dsi_call_done(s.server, &behind) != 0) {
        ret = 8;
    } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, copy_id, 0) != 0
               || send_header(s.peer, DSI_REPLY, DSI_DSICommand, behind_id, 0)
               != 0) {
        ret = 9;
    } else if (afpc_dsi_call_wait(s.server, &copy) != 0
               || afpc_dsi_call_wait(s.server, &behind) != 0
               || replies != 2) {
        ret = 10;
    }

out:

    /* The end fails the calls of a step that failed. */
    if (ret != 0) {
        loop_disconnect(s.server);

        if (sent_calls > 0) {
            afpc_dsi_call_wait(s.server, &copy);
        }

        if (sent_calls > 1) {
            afpc_dsi_call_wait(s.server, &behind);
        }
    }

    listed_session_close(&s, &l);
    listed_session_close(&other, &other_l);
    return ret;
}

/*!
 * @brief The ending mark gives a no-limit head DSI_REPLY_WAIT from the mark
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ending_mark_limits_a_head_with_no_limit(void)
{
    struct session s;
    struct dsi_call copy;
    struct dsi_watch watch;
    struct dsi_header sent;
    struct timespec sent_at;
    struct timespec marked_at;
    struct timespec marked_again;
    unsigned char found;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ring_ask(s.server, &copy, afpCopyFile, DSI_NO_LIMIT, record_reply,
                 &replies) != 0 || take_request(s.peer, &sent) != 0) {
        session_close(&s);
        return 2;
    }

    ring_restarted(s.server, &sent_at);
    afpc_dsi_watch(s.server, &watch);

    if (!watch.head || watch.due) {
        ret = 3;
    } else {
        await_time_after(&sent_at);
        (void) afpc_dsi_take_ending(s.server, DSI_ENDING_UNMOUNT, &found);
        ring_restarted(s.server, &marked_at);
        afpc_dsi_watch(s.server, &watch);

        if (!later_than(&marked_at, &sent_at)) {
            ret = 4;
        } else if (!watch.due || watch.seconds != DSI_REPLY_WAIT
                   || watch.deadline.tv_sec - marked_at.tv_sec != DSI_REPLY_WAIT
                   || watch.deadline.tv_nsec != marked_at.tv_nsec) {
            ret = 5;
        } else {
            /* The same setter's take finds its own name, taking nothing. */
            await_time_after(&marked_at);
            (void) afpc_dsi_take_ending(s.server, DSI_ENDING_UNMOUNT, &found);
            ring_restarted(s.server, &marked_again);
            ret = later_than(&marked_again, &marked_at) ? 6 : 0;
        }
    }

    (void) afpc_dsi_clear_ending(s.server, DSI_ENDING_UNMOUNT);
    afpc_dsi_watch(s.server, &watch);

    if (ret == 0 && (!watch.head || watch.due)) {
        ret = 7;
    } else if (ret == 0
               && (send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                               ntohs(sent.requestid), 0) != 0
                   || receive_all(s.server) != 0
                   || afpc_dsi_call_wait(s.server, &copy) != 0
                   || replies != 1)) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief The exit's store over a suspend's name restarts the reply clock
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_exits_store_restarts_the_clock(void)
{
    struct session s;
    struct dsi_call copy;
    struct dsi_watch watch;
    struct dsi_header sent;
    struct timespec taken_at;
    struct timespec stored_at;
    unsigned char found;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ring_ask(s.server, &copy, afpCopyFile, DSI_NO_LIMIT, record_reply,
                 &replies) != 0 || take_request(s.peer, &sent) != 0) {
        session_close(&s);
        return 2;
    }

    if (!afpc_dsi_take_ending(s.server, DSI_ENDING_SUSPEND, &found)) {
        ret = 3;
    } else {
        ring_restarted(s.server, &taken_at);
        ring_backdate(s.server, DSI_REPLY_WAIT + 1);
        await_time_after(&taken_at);
        afpc_dsi_store_exit(s.server);
        ring_restarted(s.server, &stored_at);
        afpc_dsi_watch(s.server, &watch);

        if (!later_than(&stored_at, &taken_at)) {
            ret = 4;
        } else if (!watch.due || watch.seconds != DSI_REPLY_WAIT
                   || watch.deadline.tv_sec - stored_at.tv_sec != DSI_REPLY_WAIT
                   || watch.deadline.tv_nsec != stored_at.tv_nsec) {
            ret = 5;
        }
    }

    (void) afpc_dsi_clear_ending(s.server, DSI_ENDING_EXIT);

    if (ret == 0
            && (send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                            ntohs(sent.requestid), 0) != 0
                || receive_all(s.server) != 0
                || afpc_dsi_call_wait(s.server, &copy) != 0 || replies != 1)) {
        ret = 6;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief An ending mark holds a head past its own wait; the clear restores it
 *
 * The witness's 1 s expiry marks a walk of the marked server past that wait.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ending_mark_holds_a_short_wait(void)
{
    struct session s;
    struct session witness;
    struct listener l;
    struct listener witness_l;
    struct dsi_call held;
    struct dsi_call short_wait;
    struct dsi_watch watch;
    struct dsi_header sent;
    struct timespec asked_at;
    struct timespec expired_at;
    struct timespec before_clear;
    struct timespec cleared_at;
    char line[256];
    char expected[256];
    unsigned short held_id;
    unsigned char found;
    int ret = 0;

    /* Connected second, the marked server is the first a walk reads. */
    if (listed_session_open(&witness, &witness_l) != 0) {
        return 1;
    }

    if (listed_session_open(&s, &l) != 0) {
        listed_session_close(&witness, &witness_l);
        return 2;
    }

    snprintf(s.server->server_name_printable,
             sizeof(s.server->server_name_printable), "ring");
    mark_connected(s.server);
    mark_connected(witness.server);
    forget_log();
    (void) afpc_dsi_take_ending(s.server, DSI_ENDING_UNMOUNT, &found);
    afpc_dsi_watch(s.server, &watch);

    if (watch.due
            || ring_ask(s.server, &held, afpGetVolParms, 1, NULL, NULL) != 0
            || take_request(s.peer, &sent) != 0) {
        listed_session_close(&s, &l);
        listed_session_close(&witness, &witness_l);
        return 3;
    }

    held_id = ntohs(sent.requestid);
    clock_gettime(CLOCK_MONOTONIC, &asked_at);

    if (ring_ask(witness.server, &short_wait, afpGetVolParms, 1, NULL, NULL)
            != 0 || afpc_dsi_call_wait(witness.server, &short_wait)
            != ETIMEDOUT) {
        ret = 4;
    } else if (clock_gettime(CLOCK_MONOTONIC, &expired_at) == 0
               && elapsed_ms(&asked_at, &expired_at) >= 20000) {
        printf("# the witness's 1 s expiry took %ld ms\n",
               elapsed_ms(&asked_at, &expired_at));
        ret = 4;
    } else if (__atomic_load_n(&s.server->connect_state, __ATOMIC_ACQUIRE)
               != SERVER_STATE_CONNECTED
               || afpc_dsi_call_done(s.server, &held) != 0) {
        ret = 5;
    }

    ring_restarted(s.server, &before_clear);
    (void) afpc_dsi_clear_ending(s.server, DSI_ENDING_UNMOUNT);
    ring_restarted(s.server, &cleared_at);

    if (ret == 0 && later_than(&cleared_at, &before_clear)) {
        ret = 6;
    } else if (ret == 0 && afpc_dsi_call_wait(s.server, &held) != ETIMEDOUT) {
        ret = 7;
    } else if (ret == 0) {
        ring_await_disconnected(s.server);
        await_unanswered_lines(2);
        snprintf(expected, sizeof(expected),
                 "Server 'ring': request %u (%s) unanswered for 1 s; "
                 "the connection ends", (unsigned int) held_id,
                 afp_get_command_name(afpGetVolParms));

        if (unanswered_lines(line, sizeof(line)) != 2
                || strcmp(line, expected) != 0) {
            printf("# expected \"%s\", logged \"%s\"\n", expected, line);
            ret = 8;
        }
    }

    /* The removal's end fails a call a failed step left waiting. */
    listed_session_close(&s, &l);
    listed_session_close(&witness, &witness_l);
    return ret;
}

/*!
 * @brief A request held at the wire lock takes no ID, and no answer
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unsent_request_takes_no_answer(void)
{
    struct session s;
    struct sender sender;
    struct dsi_header sent;
    pthread_t thread;
    unsigned short next;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    next = (unsigned short)(s.server->lastrequestid + 1);
    /* Another sender's frame is being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (start_sender(&sender, &thread, s.server, DSI_REPLY_WAIT) != 0) {
        pthread_mutex_unlock(&s.server->send_mutex);
        session_close(&s);
        return 2;
    }

    ring_await_reserved(s.server, 1);

    if (s.server->lastrequestid != (unsigned short)(next - 1)
            || ring_out(s.server) != 0) {
        ret = 3;
    } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, next, 0) != 0
               || receive_all(s.server) != 0
               || s.server->stats.runt_packets != 1
               || __atomic_load_n(&sender.result, __ATOMIC_ACQUIRE) != 1) {
        ret = 4;
    }

    pthread_mutex_unlock(&s.server->send_mutex);

    if (take_request(s.peer, &sent) != 0) {
        ret = ret ? ret : 5;
    } else if (ntohs(sent.requestid) != next && ret == 0) {
        ret = 6;
    }

    if (ret == 0 && (send_header(s.peer, DSI_REPLY, DSI_DSICommand, next, 0)
                     != 0 || receive_all(s.server) != 0)) {
        ret = 7;
    }

    /* The end frees a sender a failed step left waiting. */
    if (ret != 0) {
        loop_disconnect(s.server);
    }

    pthread_join(thread, NULL);

    if (ret == 0 && (sender.sent != 0 || sender.result != 0
                     || sender.replies != 1)) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*! A tickle sent on its own thread, and whether it has returned. */
struct tickler {
    struct afp_server *server;
    int done;
};

/*!
 * @brief Tickle the server, as the loop thread does when it idles
 *
 * @param[in,out] arg  the tickler, marked done when the tickle returns
 * @returns NULL
 */
static void *tickle(void *arg)
{
    struct tickler *t = arg;
    afpc_dsi_sendtickle(t->server);
    __atomic_store_n(&t->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Start a tickle and wait a second for it to return
 *
 * @param[in,out] t       the tickler
 * @param[out]    thread  receives the tickle's thread
 * @returns 0 when the tickle returned, 1 when it still waits, -1 when the
 *          thread cannot start
 */
static int tickle_returns(struct tickler *t, pthread_t *thread)
{
    t->done = 0;

    if (pthread_create(thread, NULL, tickle, t) != 0) {
        return -1;
    }

    for (int i = 0; i < 100 && !__atomic_load_n(&t->done, __ATOMIC_ACQUIRE);
            i++) {
        sleep_ms(10);
    }

    return __atomic_load_n(&t->done, __ATOMIC_ACQUIRE) ? 0 : 1;
}

/*!
 * @brief A tickle waits for no writer: a frame on its way skips it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_tickle_waits_for_no_writer(void)
{
    struct session s;
    struct tickler t;
    pthread_t thread;
    char byte;
    int rc;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    t.server = s.server;
    pthread_mutex_lock(&s.server->send_mutex);
    rc = tickle_returns(&t, &thread);
    pthread_mutex_unlock(&s.server->send_mutex);

    if (rc < 0) {
        ret = 2;
    } else {
        pthread_join(thread, NULL);
        ret = rc ? 3 : 0;
    }

    if (ret == 0 && recv(s.peer, &byte, 1, MSG_DONTWAIT) != -1) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Connect a TCP pair over the loopback, with small buffers
 *
 * A few writes fill such a connection, and TCP reports room for a write
 * only when at least its low-water mark is free, so a full connection
 * takes nothing until the peer reads; a socket pair's rules for that differ
 * between systems. The accepted socket, the test's server end, sends each
 * write at once, as afpd's DSI sockets do: with Nagle's algorithm on, a
 * write made while the last is unacknowledged waits for the other end's
 * delayed ACK, which FreeBSD can hold for more than 200 ms.
 *
 * @param[in]  l       the listener, whose receive buffer the accepted
 *                     socket inherits
 * @param[out] client  receives the connected socket
 * @param[out] peer    receives the accepted socket
 * @returns 0, or -1
 */
static int small_tcp_pair(struct listener *l, int *client, int *peer)
{
    int size = 4096;
    int nodelay = 1;
    *client = socket(AF_INET, SOCK_STREAM, 0);

    if (*client < 0) {
        return -1;
    }

    if (setsockopt(*client, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) != 0
            || setsockopt(l->fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size))
            != 0
            || afp_fake_server_connect_within(*client, &l->addr) != 0) {
        close(*client);
        return -1;
    }

    *peer = accept_within(l->fd);

    if (*peer < 0) {
        close(*client);
        return -1;
    }

    if (setsockopt(*peer, IPPROTO_TCP, TCP_NODELAY, &nodelay,
                   sizeof(nodelay)) != 0) {
        close(*peer);
        close(*client);
        return -1;
    }

    return 0;
}

/*!
 * @brief Fill a connection until it takes no more
 *
 * Once a write would block, the kernel still moves bytes from the socket's
 * buffer to the peer's, which frees room, so each pass writes until a write
 * of one byte would block, and the fill pauses and passes again until a pass
 * takes nothing.
 *
 * @param[in] fd  the socket, in blocking mode on return
 * @returns 0, or -1 when a write fails otherwise or the connection takes more
 *          than a megabyte
 */
static int fill_connection(int fd)
{
    char fill[1024];
    size_t sent = 0;
    size_t before;
    ssize_t n = 0;
    int full;
    int flags = fcntl(fd, F_GETFL);
    memset(fill, 0, sizeof(fill));
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    do {
        before = sent;

        for (size_t len = sizeof(fill); len > 0; len /= 2) {
            while (sent < 1024 * 1024 && (n = send(fd, fill, len, 0)) > 0) {
                sent += (size_t) n;
            }
        }

        full = n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
        sleep_ms(50);
    } while (full && sent != before);

    fcntl(fd, F_SETFL, flags);
    return full ? 0 : -1;
}

/*!
 * @brief Drain a connection's peer of what the fill wrote
 *
 * @param[in] fd  the peer's socket
 */
static void drain_peer(int fd)
{
    char fill[4096];
    int flags = fcntl(fd, F_GETFL);
    ssize_t n;
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    do {
        n = recv(fd, fill, sizeof(fill), 0);
    } while (n > 0);

    fcntl(fd, F_SETFL, flags);
}

/*!
 * @brief Open a session on a loopback TCP connection with small buffers
 *
 * @param[out] s  receives the session
 * @returns 0, or -1
 */
static int tcp_session_open(struct session *s)
{
    struct listener l;
    int client;
    int peer;
    int rc;

    if (session_open(s, 4096) != 0) {
        return -1;
    }

    if (listener_open(&l) != 0) {
        session_close(s);
        return -1;
    }

    rc = small_tcp_pair(&l, &client, &peer);
    listener_close(&l);

    if (rc != 0) {
        session_close(s);
        return -1;
    }

    close(s->server->fd);
    close(s->peer);
    s->server->fd = client;
    s->peer = peer;
    return 0;
}

/*!
 * @brief A tickle waits for no room: a connection that takes no more skips it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_tickle_waits_for_no_room(void)
{
    struct session s;
    struct tickler t;
    pthread_t thread;
    int rc;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (fill_connection(s.server->fd) != 0) {
        session_close(&s);
        return 2;
    }

    t.server = s.server;
    rc = tickle_returns(&t, &thread);
    drain_peer(s.peer);

    if (rc < 0) {
        ret = 3;
    } else {
        pthread_join(thread, NULL);
        ret = rc ? 4 : 0;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A tickle never leads a connection whose session has not opened
 *
 * A connect publishes the next connection CONNECTING; it takes a tickle once
 * it is CONNECTED.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_tickle_leads_no_opening_connection(void)
{
    struct session s;
    int next[2];
    int first;
    char byte;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, next) != 0) {
        session_close(&s);
        return 2;
    }

    first = s.server->fd;
    afp_server_next_connection_generation(s.server);
    afp_lock_server_list();
    s.server->fd = next[0];
    s.server->connect_state = SERVER_STATE_CONNECTING;
    afp_unlock_server_list();
    afpc_dsi_sendtickle(s.server);

    if (recv(next[1], &byte, 1, MSG_DONTWAIT) != -1) {
        ret = 3;
    } else {
        afp_lock_server_list();
        s.server->connect_state = SERVER_STATE_CONNECTED;
        afp_unlock_server_list();
        afpc_dsi_sendtickle(s.server);

        if (recv(next[1], &byte, 1, MSG_DONTWAIT) != 1) {
            ret = 4;
        }
    }

    s.server->fd = first;
    close(next[0]);
    close(next[1]);
    session_close(&s);
    return ret;
}

/*! What a restart's point found: whether it ran, whether a rival's reconnect
 *  could start, and whether the password was there for that rival. */
static int restart_point_ran;
static int restart_rival_started;
static int restart_password_seen;

/*!
 * @brief Start a rival reconnect inside a restart, as the attention thread
 *        may
 *
 * @param[in,out] server  the server the restart reconnects
 */
static void start_rival_reconnect(struct afp_server *server)
{
    restart_point_ran = 1;
    restart_password_seen = server->password[0] != '\0';
    restart_rival_started = !afp_server_reconnect_is_in_progress(server);
}

/* What the restart's point runs, set by its case on the restart's thread */
static void (*restart_action)(struct afp_server *server);

/* The seconds a wait for a case's event lasts, which only a hung case meets */
#define DEAD_WAIT 60

/* The points' arrivals, and a read's pass a case holds; a point takes the
 * lock inside the state lock. */
static pthread_mutex_t points_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t points_cond = PTHREAD_COND_INITIALIZER;
static unsigned int point_counts[128];
static int read_pass_armed;    /*!< hold the next read's pass */
static int read_pass_holding;  /*!< a read's pass is held */

/* The option that holds a frame's partial segments on this system, its value
 * while it holds, and whether the hold lasts through the frame's last send */
#if (defined(__linux__) || defined(__sun)) && defined(TCP_CORK)
#define FRAME_HOLD TCP_CORK
#define FRAME_HOLDING 1
#define FRAME_HELD_TO_LAST 1
#elif defined(__APPLE__) && defined(TCP_NOPUSH)
#define FRAME_HOLD TCP_NOPUSH
#define FRAME_HOLDING 1
#define FRAME_HELD_TO_LAST 0
#define FRAME_HOLD_NEEDS_ROOM 1
#elif defined(__NetBSD__) || defined(__DragonFly__)
#define FRAME_HOLD TCP_NODELAY
#define FRAME_HOLDING 0
#define FRAME_HELD_TO_LAST 0
#elif (defined(__FreeBSD__) || defined(__OpenBSD__)) && defined(TCP_NOPUSH)
#define FRAME_HOLD TCP_NOPUSH
#define FRAME_HOLDING 1
#define FRAME_HELD_TO_LAST 1
#define FRAME_HOLD_NEEDS_ROOM 1
#endif

/* Each send's hold and bytes, while a case records them */
static int pieces_recorded;
static unsigned int piece_count;
static int piece_held[256];
static size_t piece_len[256];
/* The monotonic time at the next send's point, while a case arms it */
static int piece_clock_armed;
static struct timespec piece_clock;

/*!
 * @brief Whether a socket holds its partial segments back
 *
 * @param[in] fd  the socket
 * @returns 1 where it holds, else 0
 */
static int holding(int fd)
{
#ifdef FRAME_HOLD
    int value = 0;
    socklen_t len = sizeof(value);

    if (getsockopt(fd, IPPROTO_TCP, FRAME_HOLD, &value, &len) != 0) {
        return 0;
    }

    return (value != 0) == FRAME_HOLDING;
#else
    (void) fd;
    return 0;
#endif
}

/*!
 * @brief Turn Nagle's algorithm off on a socket, as a connect does
 *
 * @param[in] fd  the socket
 * @returns 0, or -1
 */
static int nodelay_on(int fd)
{
    int on = 1;
    return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

/*!
 * @brief The program's test points
 *
 * @param[in] point   the point reached
 * @param[in] object  the point's object
 * @returns 0
 */
static int test_points(enum afpc_point point, void *object)
{
    if (point == AFPC_POINT_RESTART_PASSWORD && restart_action) {
        restart_action(object);
    }

    pthread_mutex_lock(&points_lock);
    point_counts[point]++;

    if (point == AFPC_POINT_FRAME_PIECE && pieces_recorded
            && piece_count < sizeof(piece_held) / sizeof(piece_held[0])) {
        const struct afpc_frame_piece *p = object;
        piece_held[piece_count] = holding(p->fd);
        piece_len[piece_count++] = p->len;
    }

    if (point == AFPC_POINT_FRAME_PIECE && piece_clock_armed) {
        piece_clock_armed = 0;
        clock_gettime(CLOCK_MONOTONIC, &piece_clock);
    }

    if (point == AFPC_POINT_READ_PASS && read_pass_armed) {
        read_pass_armed = 0;
        read_pass_holding = 1;

        while (read_pass_holding) {
            pthread_cond_broadcast(&points_cond);
            pthread_cond_wait(&points_cond, &points_lock);
        }
    }

    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return 0;
}

/*!
 * @brief A point's arrivals so far
 *
 * @param[in] point  the point
 * @returns its arrivals
 */
static unsigned int point_count(enum afpc_point point)
{
    unsigned int count;
    pthread_mutex_lock(&points_lock);
    count = point_counts[point];
    pthread_mutex_unlock(&points_lock);
    return count;
}

/*!
 * @brief Wait until a point has this many arrivals, or a read's pass is held
 *
 * @param[in] point  the point
 * @param[in] count  the arrivals, or 0 for AFPC_POINT_READ_PASS's hold
 * @returns 0, or -1 at the dead wait
 */
static int point_await(enum afpc_point point, unsigned int count)
{
    struct timespec dead;
    int waited = 0;
    int reached;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!(reached = count ? point_counts[point] >= count
                       : read_pass_holding) && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    pthread_mutex_unlock(&points_lock);
    return reached ? 0 : -1;
}

/*!
 * @brief Hold the next read's receive pass, or let a held one go
 *
 * @param[in] hold  1 to hold, 0 to let go
 */
static void hold_read_pass(int hold)
{
    pthread_mutex_lock(&points_lock);
    read_pass_armed = hold;
    read_pass_holding = 0;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief A restart keeps its reconnect from the password's write to its wipe
 *
 * The point runs once the password is written. The restart fails: the server
 * has no signature.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_restart_keeps_its_reconnect(void)
{
    struct addrinfo hints;
    struct addrinfo *address = NULL;
    struct session s;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    int ret = 0;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (getaddrinfo("127.0.0.1", "548", &hints, &address) != 0) {
        session_close(&s);
        return 2;
    }

    s.server->connect_state = SERVER_STATE_DISCONNECTED;
    restart_point_ran = 0;
    restart_rival_started = 0;
    restart_password_seen = 0;
    memset(mesg, 0, sizeof(mesg));
    restart_action = start_rival_reconnect;

    if (afp_server_restart(s.server, address, login_password(), mesg, &len,
                           sizeof(mesg)) != -1) {
        ret = 3;
    }

    restart_action = NULL;

    if (ret == 0 && !restart_point_ran) {
        ret = 4;
    } else if (ret == 0 && restart_rival_started) {
        ret = 5;
    } else if (ret == 0 && !restart_password_seen) {
        ret = 6;
    } else if (ret == 0 && s.server->password[0] != '\0') {
        ret = 7;
    } else if (ret == 0 && afp_server_reconnect_is_in_progress(s.server)) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A restart leaves a live session as it is, and refuses a marked one
 *
 * @param[in] marked  1 for the disconnected session under the mark
 * @returns 0, or the number of the step that failed
 */
static int utest_a_restart_leaves_a_live_session(int marked)
{
    struct addrinfo hints;
    struct addrinfo *address = NULL;
    struct addrinfo *kept = NULL;
    struct session s;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int generation;
    int fd;
    int ret = 0;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (getaddrinfo("127.0.0.1", "548", &hints, &address) != 0) {
        session_close(&s);
        return 2;
    }

    if (getaddrinfo("127.0.0.1", "548", &hints, &kept) != 0) {
        freeaddrinfo(address);
        session_close(&s);
        return 2;
    }

    /* The list in use, which the server frees with itself */
    s.server->address = kept;
    s.server->used_address = kept;

    if (marked) {
        s.server->connect_state = SERVER_STATE_DISCONNECTED;

        if (afp_server_prepare_end(s.server, 0) != AFP_END_TOOK) {
            ret = 3;
        }
    }

    generation = afp_server_connection_generation(s.server);
    fd = s.server->fd;
    errno = 0;

    if (ret == 0 && afp_server_restart(s.server, address, login_password(),
                                       mesg, &len, sizeof(mesg))
            != (marked ? -1 : 0)) {
        ret = 4;
    } else if (ret == 0 && marked && errno != ECONNABORTED) {
        ret = 5;
    } else if (ret == 0 && !marked
               && (afp_server_connection_generation(s.server) != generation
                   || s.server->fd != fd || s.server->used_address != kept)) {
        ret = 6;
    } else if (ret == 0 && s.server->password[0] != '\0') {
        ret = 7;
    }

    (void) afpc_dsi_clear_ending(s.server, DSI_ENDING_UNMOUNT);
    session_close(&s);
    return ret;
}

/*! A write through a volume of a session, on its own thread. */
struct volume_write {
    struct afp_volume volume;
    char *data;
    uint64_t len;
    uint64_t written;
    int result;
    int done;  /*!< 1 once the write has returned */
    pthread_t thread;
};

/*!
 * @brief Write the data through the volume, as ll_write() does
 *
 * @param[in,out] arg  the write, whose result receives afp_writeext()'s
 * @returns NULL
 */
static void *write_through(void *arg)
{
    struct volume_write *w = arg;
    w->result = afp_writeext(&w->volume, 9, 0, 0, w->len, w->data,
                             &w->written);
    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Run the receiver until a write has returned, or 10 s have gone
 *
 * One pass may end inside a reply that comes in pieces.
 *
 * @param[in] s  the session
 * @param[in] w  the write
 * @returns 0, or -1 when the receiver fails or the write has not returned
 */
static int receive_until_done(const struct session *s,
                              const struct volume_write *w)
{
    for (int pass = 0; pass < 50
            && !__atomic_load_n(&w->done, __ATOMIC_ACQUIRE); pass++) {
        if (receive_all(s->server) != 0) {
            return -1;
        }
    }

    return __atomic_load_n(&w->done, __ATOMIC_ACQUIRE) ? 0 : -1;
}

/*!
 * @brief Start a write through a volume of a session, on its own thread
 *
 * @param[in]  s     the session
 * @param[out] w     receives the write
 * @param[in]  data  the data
 * @param[in]  len   bytes of data
 * @returns 0, or -1 when the thread does not start
 */
static int start_write(const struct session *s, struct volume_write *w,
                       char *data, uint64_t len)
{
    memset(w, 0, sizeof(*w));
    w->volume.server = s->server;
    w->data = data;
    w->len = len;
    w->result = 1;
    return pthread_create(&w->thread, NULL, write_through, w) == 0 ? 0 : -1;
}

/*!
 * @brief Wait for a write to end, cut loose first when a step failed
 *
 * The disconnect frees a writer blocked in its write or waiting for its
 * reply, and fails at once one that queues after it.
 *
 * @param[in]     s       the session
 * @param[in,out] w       the write
 * @param[in]     failed  whether a step of the test failed
 * @returns 1 when the write succeeded and wrote all its data, 0 otherwise
 */
static int end_write(const struct session *s, struct volume_write *w,
                     int failed)
{
    if (failed) {
        loop_disconnect(s->server);
    }

    pthread_join(w->thread, NULL);
    return w->result == 0 && w->written == w->len;
}

/*!
 * @brief Do nothing, so a signal only interrupts the thread's blocked call
 *
 * @param[in] signal_number  unused
 */
static void interrupt(int signal_number)
{
    (void) signal_number;
}

/*!
 * @brief Start or stop recording each send of a frame: its bytes and whether
 *        it runs held
 *
 * @param[in] on  1 to start afresh, 0 to stop
 */
static void record_pieces(int on)
{
    pthread_mutex_lock(&points_lock);

    if (on) {
        piece_count = 0;
    }

    pieces_recorded = on;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Take the monotonic time at the next send of a frame, before the
 *        send, so that a restart after it is the send path's own
 */
static void arm_piece_clock(void)
{
    pthread_mutex_lock(&points_lock);
    piece_clock_armed = 1;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief The armed reading of the monotonic time, once its send has come
 *
 * @param[out] at  receives it
 * @returns 0, or -1 where no send has come
 */
static int piece_clock_reading(struct timespec *at)
{
    int ret;
    pthread_mutex_lock(&points_lock);
    ret = piece_clock_armed ? -1 : 0;
    *at = piece_clock;
    pthread_mutex_unlock(&points_lock);
    return ret;
}

/*!
 * @brief Fill data whose four-byte words hold their own index, so no
 *        stretch of it repeats another
 *
 * @param[out] data  the data
 * @param[in]  len   its bytes, a multiple of 4
 */
static void fill_indexed(char *data, size_t len)
{
    for (size_t i = 0; i < len; i += 4) {
        uint32_t word = htonl((uint32_t)(i / 4));
        memcpy(data + i, &word, sizeof(word));
    }
}

/*!
 * @brief Set a session's connection to hold its frames, as a connect does
 *        where its send buffer keeps room beside a held tail
 *
 * @param[in,out] s  the session
 * @returns 0, or -1 where the setup fails or the system holds and the
 *          connection does not
 */
static int hold_ready(struct session *s)
{
    /* Room beside a held tail for TCP_NOPUSH, below NetBSD amd64's cap of
     * 209,715 bytes */
    int buffer = 196608;

    if (nodelay_on(s->server->fd) != 0
            || setsockopt(s->server->fd, SOL_SOCKET, SO_SNDBUF, &buffer,
                          sizeof(buffer)) != 0) {
        return -1;
    }

    s->server->hold_frames = afpc_dsi_may_hold(s->server->fd);
#ifdef FRAME_HOLD
    return s->server->hold_frames ? 0 : -1;
#else
    return 0;
#endif
}

/*!
 * @brief A write a signal cuts short again and again goes on where it stopped
 *
 * Until the frame's last bytes are in the buffer, the writer blocks in its
 * write before each 64 KiB the peer reads, and the signal cuts it short.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_interrupted_write_goes_on(void)
{
    static char data[1U << 20];
    static char got[1U << 20];
    /* FPWriteExt of fork 9 at offset 0, its count 1 MiB. */
    static const unsigned char parameters[20] = {
        afpWriteExt, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0x10, 0, 0,
    };
    unsigned char got_parameters[sizeof(parameters)];
    struct session s;
    struct volume_write w;
    struct sigaction action;
    struct sigaction before;
    struct dsi_header head;
    uint64_t written = hton64(sizeof(data));
#if defined(FRAME_HOLD) && !FRAME_HELD_TO_LAST
    /* Ending the hold sends nothing: all but the last piece, then the piece */
    const unsigned int own = 2;
#else
    const unsigned int own = 1;
#endif
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    fill_indexed(data, sizeof(data));
    memset(&action, 0, sizeof(action));
    action.sa_handler = interrupt;

    if (limit_reads(s.peer) != 0
            || sigaction(SIGUSR1, &action, &before) != 0) {
        session_close(&s);
        return 2;
    }

    if (hold_ready(&s) != 0) {
        sigaction(SIGUSR1, &before, NULL);
        session_close(&s);
        return 10;
    }

    record_pieces(1);

    if (start_write(&s, &w, data, sizeof(data)) != 0) {
        record_pieces(0);
        sigaction(SIGUSR1, &before, NULL);
        session_close(&s);
        return 3;
    }

    if (recv(s.peer, &head, sizeof(head), MSG_WAITALL)
            != (ssize_t) sizeof(head)
            || recv(s.peer, got_parameters, sizeof(got_parameters),
                    MSG_WAITALL) != (ssize_t) sizeof(got_parameters)) {
        ret = 4;
    }

    for (size_t done = 0; ret == 0 && done < sizeof(got); done += 65536) {
        sleep_ms(5);

        if (pthread_kill(w.thread, SIGUSR1) != 0
                || recv_whole(s.peer, got + done, 65536) != 0) {
            ret = 5;
        }
    }

    if (ret == 0 && (ntohl(head.length) != sizeof(parameters) + sizeof(data)
                     || memcmp(got_parameters, parameters,
                               sizeof(parameters)) != 0
                     || memcmp(got, data, sizeof(data)) != 0)) {
        ret = 6;
    } else if (ret == 0 && (send_frame(s.peer, DSI_REPLY, DSI_DSIWrite,
                                       ntohs(head.requestid), &written,
                                       sizeof(written)) != 0
                            || receive_until_done(&s, &w) != 0)) {
        ret = 7;
    }

    if (!end_write(&s, &w, ret != 0) && ret == 0) {
        ret = 8;
    }

    record_pieces(0);

    /* A signal cut a send short, so the frame took a send more than its own */
    if (ret == 0 && piece_count <= own) {
        ret = 11;
    }

#ifdef FRAME_HOLD
    int unheld = 0;

    /* Every send the signals cut short goes on held; where ending the hold
     * sends nothing, from the first unheld send on, the last piece's 36 bytes */
    for (unsigned int i = 0; ret == 0 && i < piece_count; i++) {
        unheld |= !piece_held[i];

        if (unheld && (FRAME_HELD_TO_LAST || piece_held[i]
                       || piece_len[i] != 36)) {
            ret = 9;
        }
    }

    if (ret == 0 && !FRAME_HELD_TO_LAST && !unheld) {
        ret = 9;
    }

#endif
    sigaction(SIGUSR1, &before, NULL);
    session_close(&s);
    return ret;
}

/*!
 * @brief A write takes its slot's wait, whatever its size
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_write_takes_its_slots_wait(void)
{
    static char data[128U * 1024U];
    static unsigned char rest[20U + sizeof(data)];
    static const uint64_t sizes[] = { sizeof(data), 96U * 1024U };
    struct session s;
    struct volume_write w;
    struct dsi_watch watch;
    struct dsi_header head;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (limit_reads(s.peer) != 0) {
        session_close(&s);
        return 2;
    }

    for (size_t i = 0; ret == 0 && i < sizeof(sizes) / sizeof(sizes[0]);
            i++) {
        uint64_t written = hton64(sizes[i]);

        if (start_write(&s, &w, data, sizes[i]) != 0) {
            ret = 3;
            break;
        }

        if (recv_whole(s.peer, &head, sizeof(head)) != 0
                || recv_whole(s.peer, rest, 20U + (size_t) sizes[i]) != 0) {
            ret = 4;
        } else {
            afpc_dsi_watch(s.server, &watch);

            if (!watch.head || !watch.called || !watch.due
                    || watch.command != afpWriteExt
                    || watch.requestid != ntohs(head.requestid)
                    || watch.seconds != DSI_REPLY_WAIT) {
                ret = 5;
            } else if (send_frame(s.peer, DSI_REPLY, DSI_DSIWrite,
                                  ntohs(head.requestid), &written,
                                  sizeof(written)) != 0
                       || receive_until_done(&s, &w) != 0) {
                ret = 6;
            }
        }

        if (!end_write(&s, &w, ret != 0) && ret == 0) {
            ret = 7;
        }
    }

    session_close(&s);
    return ret;
}

/*! A command a volume's primitive sends, on its own thread. */
struct volume_command {
    struct afp_volume volume;
    unsigned char command;
    int result;
    pthread_t thread;
};

/*!
 * @brief Send a volume_command's command through its primitive
 *
 * @param[in,out] arg  the command, whose result receives the primitive's
 * @returns NULL
 */
static void *send_command(void *arg)
{
    struct volume_command *c = arg;
    char from[] = "a";
    char to[] = "b";

    switch (c->command) {
    case afpCopyFile:
        c->result = afp_copyfile(&c->volume, AFP_ROOT_DID, from,
                                 AFP_ROOT_DID, to);
        break;

    case afpMoveAndRename:
        c->result = afp_moveandrename(&c->volume, AFP_ROOT_DID, AFP_ROOT_DID,
                                      from, NULL, to);
        break;

    case afpFlushFork:
        c->result = afp_flushfork(&c->volume, 9, 0);
        break;

    case afpSyncFork:
        c->result = afp_syncfork(&c->volume, 9, 0);
        break;

    default:
        c->result = afp_closefork(c->volume.server, 9, 0);
        break;
    }

    return NULL;
}

/*!
 * @brief A copy, a move, a fork's flush and its sync lead with no limit
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_disk_commands_lead_with_no_limit(void)
{
    static const struct {
        unsigned char command;
        unsigned int seconds;
    } commands[] = {
        { afpCopyFile, DSI_NO_LIMIT },
        { afpMoveAndRename, DSI_NO_LIMIT },
        { afpFlushFork, DSI_NO_LIMIT },
        { afpSyncFork, DSI_NO_LIMIT },
        { afpCloseFork, DSI_REPLY_WAIT },
    };
    unsigned char request[64];
    struct session s;
    struct volume_command c;
    struct dsi_watch watch;
    struct dsi_header head;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (limit_reads(s.peer) != 0) {
        session_close(&s);
        return 2;
    }

    for (size_t i = 0; ret == 0 && i < sizeof(commands) / sizeof(commands[0]);
            i++) {
        memset(&c, 0, sizeof(c));
        c.volume.server = s.server;
        c.volume.path_encoding = kFPUTF8Name;
        c.command = commands[i].command;
        c.result = 1;

        if (pthread_create(&c.thread, NULL, send_command, &c) != 0) {
            ret = 3;
            break;
        }

        if (recv_whole(s.peer, &head, sizeof(head)) != 0
                || ntohl(head.length) > sizeof(request)
                || recv_whole(s.peer, request, ntohl(head.length)) != 0) {
            ret = 4;
        } else {
            afpc_dsi_watch(s.server, &watch);

            if (!watch.head || !watch.called
                    || watch.command != commands[i].command
                    || watch.requestid != ntohs(head.requestid)
                    || watch.seconds != commands[i].seconds
                    || watch.due != (commands[i].seconds != DSI_NO_LIMIT)) {
                printf("# %s: %u s, due %d\n",
                       afp_get_command_name(commands[i].command),
                       watch.seconds, watch.due);
                ret = 5;
            } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                                   ntohs(head.requestid), 0) != 0
                       || receive_all(s.server) != 0) {
                ret = 6;
            }
        }

        /* The end fails a request a failed step left waiting. */
        if (ret != 0) {
            loop_disconnect(s.server);
        }

        pthread_join(c.thread, NULL);

        if (ret == 0 && c.result != 0) {
            ret = 7;
        }
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Answer the next request, of the given command, with the given reply
 *
 * The receive buffer is first filled with 'x', which no reply here holds, so
 * a read past a reply's end finds no earlier reply's bytes.
 *
 * @param[in] s        the session, its peer's reads limited by limit_reads()
 * @param[in] command  the AFP command the request must carry
 * @param[in] answer   the reply's bytes after its DSI header
 * @param[in] len      bytes of answer
 * @returns 0, or -1 when the request does not arrive, carries another
 *          command, or the reply is not read
 */
static int answer_request(const struct session *s, unsigned char command,
                          const void *answer, uint32_t len)
{
    struct dsi_header head;
    unsigned char request[64];
    uint32_t request_len;
    memset(s->server->incoming_buffer, 'x', (size_t) s->server->bufsize);

    if (recv(s->peer, &head, sizeof(head), MSG_WAITALL)
            != (ssize_t) sizeof(head)) {
        return -1;
    }

    request_len = ntohl(head.length);

    if (request_len == 0 || request_len > sizeof(request)
            || recv(s->peer, request, request_len, MSG_WAITALL)
            != (ssize_t) request_len
            || request[0] != command
            || send_frame(s->peer, DSI_REPLY, DSI_DSICommand,
                          ntohs(head.requestid), answer, len) != 0
            || receive_all(s->server) != 0) {
        return -1;
    }

    return 0;
}

/*! An FPMapID on its own thread, and the name it gave. */
struct id_mapping {
    struct afp_server *server;
    unsigned char subfunction;
    char name[AFPC_MAX_NAME_BYTES];
    int result;
};

/*!
 * @brief Ask the server for user 1000's name, as a mount's mapping does
 *
 * @param[in,out] arg  the mapping, which receives the name and the result
 * @returns NULL
 */
static void *map_id(void *arg)
{
    struct id_mapping *m = arg;
    m->result = afp_mapid(m->server, m->subfunction, 1000, m->name);
    return NULL;
}

/*!
 * @brief Run a call on its own thread and answer the request it sends
 *
 * @param[in]     s        the session
 * @param[in]     command  the AFP command the request must carry
 * @param[in]     answer   the reply's bytes after its DSI header
 * @param[in]     len      bytes of answer
 * @param[in]     call     the call, run on the thread
 * @param[in,out] arg      what the call takes and gives back
 * @returns 0, or -1 when the request does not arrive or the reply is not
 *          read
 */
static int answer_call(const struct session *s, unsigned char command,
                       const void *answer, uint32_t len,
                       void *(*call)(void *), void *arg)
{
    pthread_t thread;
    int rc;

    if (pthread_create(&thread, NULL, call, arg) != 0) {
        return -1;
    }

    rc = answer_request(s, command, answer, len);

    /* The disconnect fails the request, sent or still to come. */
    if (rc != 0) {
        loop_disconnect(s->server);
    }

    pthread_join(thread, NULL);
    return rc;
}

/*!
 * @brief Ask for user 1000's name on a thread and answer with the given reply
 *
 * @param[in]  s            the session
 * @param[in]  subfunction  the request's subfunction
 * @param[in]  answer       the reply's bytes after its DSI header
 * @param[in]  len          bytes of answer
 * @param[out] m            receives the mapping, its name and its result
 * @returns 0, or -1 when the request does not arrive or the reply is not
 *          read
 */
static int answer_mapid(const struct session *s, unsigned char subfunction,
                        const void *answer, uint32_t len,
                        struct id_mapping *m)
{
    memset(m, 0, sizeof(*m));
    m->server = s->server;
    m->subfunction = subfunction;
    m->result = 1;
    return answer_call(s, afpMapID, answer, len, map_id, m);
}

/*!
 * @brief An FPMapID reply's name is read where the reply puts it
 *
 * A UTF-8 name's length takes two bytes, a Mac Roman name's one, so a 17-byte
 * reply holds an empty Mac Roman name; a name past the reply's end fails.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_mapid_reads_the_name(void)
{
    static const unsigned char utf8[] = {
        0, 6, 't', 'e', 's', 't', 0xc3, 0xa9
    };
    static const unsigned char roman[] = { 4, 't', 'e', 's', 't' };
    static const unsigned char cut[] = { 0, 200, 'c', 'u', 't' };
    static const unsigned char empty[] = { 0 };
    static const unsigned char roman_cut[] = { 200, 'c', 'u', 't' };
    struct session s;
    struct id_mapping m;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (limit_reads(s.peer) != 0) {
        ret = 2;
    } else if (answer_mapid(&s, kUserIDToUTF8Name, utf8, sizeof(utf8), &m)
               != 0 || m.result != 0 || strcmp(m.name, "test\xc3\xa9") != 0) {
        ret = 3;
    } else if (answer_mapid(&s, kUserIDToName, roman, sizeof(roman), &m)
               != 0 || m.result != 0 || strcmp(m.name, "test") != 0) {
        ret = 4;
    } else if (answer_mapid(&s, kUserIDToUTF8Name, cut, sizeof(cut), &m)
               != 0 || m.result == 0 || m.name[0] != '\0') {
        ret = 5;
    } else if (answer_mapid(&s, kUserIDToName, empty, sizeof(empty), &m)
               != 0 || m.result != 0 || m.name[0] != '\0') {
        ret = 6;
    } else if (answer_mapid(&s, kUserIDToName, roman_cut, sizeof(roman_cut),
                            &m) != 0 || m.result == 0 || m.name[0] != '\0') {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Find a volume's mapping on a thread of its own, as a mount does
 *
 * @param[in,out] volume  the volume
 * @returns NULL
 */
static void *detect_mapping(void *volume)
{
    afp_detect_mapping(volume);
    return NULL;
}

/*!
 * @brief Run a mount's mapping against a server that gives the local user's ID
 *
 * @param[in]  local_name  the local user's name
 * @param[in]  unix_privs  1 for a volume with UNIX privileges, 0 for one
 *                         without, whose mapping asks the server nothing
 * @param[in]  answer      the FPMapID reply's bytes after its DSI header, or
 *                         NULL for a mapping that asks no name
 * @param[in]  len         bytes of answer
 * @param[out] mapping     receives the volume's mapping
 * @returns 0, or -1 when a request does not arrive, carries another
 *          command or comes unasked for, or a reply is not read
 */
static int map_against(const char *local_name, int unix_privs,
                       const void *answer, uint32_t len, int *mapping)
{
    /* FPGetUserInfo's answers as afpd packs them: the bitmap, then the one
     * ID it names, 1000. */
    static const unsigned char user_id[] = {
        0, kFPGetUserInfo_USER_ID, 0, 0, 0x03, 0xe8
    };
    static const unsigned char group_id[] = {
        0, kFPGetUserInfo_PRI_GROUPID, 0, 0, 0x03, 0xe8
    };
    struct session s;
    struct afp_volume volume;
    struct dsi_header head;
    pthread_t thread;
    int rc = 0;

    if (session_open(&s, 4096) != 0) {
        return -1;
    }

    memset(&volume, 0, sizeof(volume));
    volume.server = s.server;
    volume.attributes = kSupportsUTF8Names;
    volume.extra_flags = unix_privs ? VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX : 0;
    volume.mapping = AFP_MAPPING_UNKNOWN;
    s.server->passwd.pw_uid = 1000;
    snprintf(s.server->passwd_name, sizeof(s.server->passwd_name), "%s",
             local_name);

    if (limit_reads(s.peer) != 0
            || pthread_create(&thread, NULL, detect_mapping, &volume) != 0) {
        session_close(&s);
        return -1;
    }

    if (unix_privs
            && (answer_request(&s, afpGetUserInfo, user_id,
                               sizeof(user_id)) != 0
                || answer_request(&s, afpGetUserInfo, group_id,
                                  sizeof(group_id)) != 0
                || (answer != NULL
                    && answer_request(&s, afpMapID, answer, len) != 0))) {
        loop_disconnect(s.server);
        rc = -1;
    }

    pthread_join(thread, NULL);

    /* A mapping that asks no name leaves nothing more on the wire. */
    if (rc == 0 && answer == NULL
            && recv(s.peer, &head, sizeof(head), MSG_DONTWAIT) >= 0) {
        rc = -1;
    }

    *mapping = volume.mapping;
    session_close(&s);
    return rc;
}

/*!
 * @brief A server knowing the local user's ID and name makes the IDs common
 *
 * The name must reach the mapping's buffer. No name is asked for a user the
 * passwd database lacks, and nothing on a volume without UNIX privileges.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_mapping_finds_common_ids(void)
{
    static const unsigned char name[] = { 0, 4, 't', 'e', 's', 't' };
    int mapping = AFP_MAPPING_UNKNOWN;

    if (map_against("test", 1, name, sizeof(name), &mapping) != 0) {
        return 1;
    } else if (mapping != AFP_MAPPING_COMMON) {
        return 2;
    } else if (map_against("", 1, NULL, 0, &mapping) != 0) {
        return 3;
    } else if (mapping != AFP_MAPPING_LOGINIDS) {
        return 4;
    }

    if (map_against("test", 0, NULL, 0, &mapping) != 0) {
        return 5;
    } else if (mapping != AFP_MAPPING_LOGINIDS) {
        return 6;
    }

    return 0;
}

/*! An FPGetUserInfo on its own thread, and the IDs it gave. */
struct user_info {
    struct afp_server *server;
    unsigned short bitmap;
    unsigned int uid;
    unsigned int gid;
    int result;
};

/*!
 * @brief Ask the server for the session's user's IDs the bitmap names
 *
 * @param[in,out] arg  the request, which receives the IDs and the result
 * @returns NULL
 */
static void *get_user_info(void *arg)
{
    struct user_info *u = arg;
    u->result = afp_getuserinfo(u->server, 1, 0, u->bitmap, &u->uid,
                                &u->gid);
    return NULL;
}

/*!
 * @brief Ask for the user's IDs on a thread and answer with the given reply
 *
 * Both IDs start as 7, which an ID the call does not give keeps.
 *
 * @param[in]  s       the session
 * @param[in]  bitmap  the IDs to ask for
 * @param[in]  answer  the reply's bytes after its DSI header
 * @param[in]  len     bytes of answer
 * @param[out] u       receives the request, its IDs and its result
 * @returns 0, or -1 when the request does not arrive or the reply is not
 *          read
 */
static int answer_user_info(const struct session *s, unsigned short bitmap,
                            const void *answer, uint32_t len,
                            struct user_info *u)
{
    memset(u, 0, sizeof(*u));
    u->server = s->server;
    u->bitmap = bitmap;
    u->uid = 7;
    u->gid = 7;
    u->result = 1;
    return answer_call(s, afpGetUserInfo, answer, len, get_user_info, u);
}

/*!
 * @brief Read a socket's receive low-water mark or receive buffer
 *
 * @param[in] fd    the socket
 * @param[in] name  SO_RCVLOWAT or SO_RCVBUF
 * @returns the option's bytes, or -1
 */
static int socket_option(int fd, int name)
{
    int value = 0;
    socklen_t len = sizeof(value);
    return getsockopt(fd, SOL_SOCKET, name, &value, &len) == 0 ? value : -1;
}

/*!
 * @brief Tell whether a socket keeps a receive low-water mark it is given
 *
 * @param[in] fd  the socket, whose mark is one byte on return
 * @returns 1 when it does, 0 otherwise
 */
static int keeps_low_water_mark(int fd)
{
    int mark = 2;
    int kept = setsockopt(fd, SOL_SOCKET, SO_RCVLOWAT, &mark,
                          sizeof(mark)) == 0
               && socket_option(fd, SO_RCVLOWAT) == 2;
    mark = 1;
    setsockopt(fd, SOL_SOCKET, SO_RCVLOWAT, &mark, sizeof(mark));
    return kept;
}

/*!
 * @brief Say in the run's log that a case has nothing to check here
 *
 * The case still passes: TEST_int() reports a case's result, never a skip.
 *
 * @param[in] why  what the platform lacks for the case
 */
static void say_nothing_to_check(const char *why)
{
    printf("# nothing to check: %s\n", why);
}

/*!
 * @brief Wait, 2 s at most, until a socket holds a number of bytes
 *
 * Over TCP a write reaches the other end some time after it returns.
 *
 * @param[in] fd     the socket
 * @param[in] bytes  the bytes, 256 KiB at most
 * @returns 1 once they wait, 0 otherwise
 */
static int bytes_wait(int fd, size_t bytes)
{
    static char peek[262144];
    ssize_t queued = 0;

    for (int i = 0; i < 200 && queued < (ssize_t) bytes; i++) {
        sleep_ms(10);
        queued = recv(fd, peek, min(bytes, sizeof(peek)),
                      MSG_PEEK | MSG_DONTWAIT);
    }

    return queued >= (ssize_t) bytes;
}

/*!
 * @brief Give a socket the largest receive buffer it takes of 512, 256 and
 *        192 KiB
 *
 * @param[in] fd  the socket
 * @returns the buffer the socket reports, or -1 when it takes none
 */
static int large_receive_buffer(int fd)
{
    static const int sizes[] = { 524288, 262144, 196608 };

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        if (setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sizes[i],
                       sizeof(sizes[i])) == 0) {
            return socket_option(fd, SO_RCVBUF);
        }
    }

    return -1;
}

/*!
 * @brief Write the header of a read reply and the first bytes of its
 *        payload, and wait until they reach the session's socket
 *
 * @param[in] s        the session
 * @param[in] id       the reply's request ID
 * @param[in] length   payload bytes the header announces
 * @param[in] payload  the payload
 * @param[in] first    payload bytes to write with the header
 * @returns 0, or -1
 */
static int send_reply_start(const struct session *s, unsigned short id,
                            uint32_t length, const char *payload,
                            size_t first)
{
    char frame[sizeof(struct dsi_header) + 1024];
    struct dsi_header header = dsi_header_of(DSI_REPLY, DSI_DSICommand, id,
                                             length);
    size_t len = sizeof(header) + first;

    if (first > sizeof(frame) - sizeof(header)) {
        return -1;
    }

    memcpy(frame, &header, sizeof(header));
    memcpy(frame + sizeof(header), payload, first);

    if (write(s->peer, frame, len) != (ssize_t) len) {
        return -1;
    }

    return bytes_wait(s->server->fd, len) ? 0 : -1;
}

/*!
 * @brief With part of a reply's payload read, the connection waits for the
 *        rest whole
 *
 * A read reply arrives in two pieces over TCP. After the first the socket
 * holds back until the rest waits, and once the reply is whole it reports
 * the first byte again. The reply is 8 KiB, so its rest fits half of a
 * default receive buffer of 16 KiB, as OpenBSD's is.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reply_remainder_is_awaited_whole(void)
{
    static char payload[8192];
    static char got[sizeof(payload)];
    const size_t first = 1000;
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    unsigned short id = 0;
    int rcvbuf;
    int awaited;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (!keeps_low_water_mark(s.server->fd)) {
        say_nothing_to_check("the socket refuses a receive low-water mark");
        session_close(&s);
        return 0;
    }

    rcvbuf = socket_option(s.server->fd, SO_RCVBUF);

    if (rcvbuf < 0) {
        session_close(&s);
        return 2;
    }

    awaited = (int) min(sizeof(payload) - first, (size_t) rcvbuf / 2);

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (char)(i * 11 + 3);
    }

    memset(&rx, 0, sizeof(rx));
    rx.data = got;
    rx.maxsize = sizeof(got);

    if (awaited < 2) {
        ret = 3;
    } else if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0
               || send_reply_start(&s, id, sizeof(payload), payload, first)
               != 0 || receive_all(s.server) != 0 || rx.size != first) {
        ret = 4;
    } else if (socket_option(s.server->fd, SO_RCVLOWAT) != awaited) {
        ret = 5;
    } else if (write(s.peer, payload + first, sizeof(payload) - first)
               != (ssize_t)(sizeof(payload) - first)
               || receive_all(s.server) != 0) {
        ret = 6;
    } else if (afpc_dsi_call_done(s.server, &pending) != 1
               || rx.size != sizeof(payload)
               || memcmp(got, payload, sizeof(payload)) != 0) {
        ret = 7;
    } else if (socket_option(s.server->fd, SO_RCVLOWAT) != 1) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A receive pass that finds no bytes returns
 *
 * The loop calls the receiver for a socket that reported readable; one
 * whose bytes are gone by then gives the pass nothing, and the pass does
 * not wait for them.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pass_without_bytes_returns(void)
{
    struct session s;
    struct receive_call call;
    pthread_t thread;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    call.server = s.server;
    call.started = 0;
    call.result = -9;

    if (pthread_create(&thread, NULL, receive_once, &call) != 0) {
        session_close(&s);
        return 2;
    }

    if (receiver_result(&call, -9) != 0) {
        ret = 3;
    }

    /* A receiver that waits in its read ends with this frame. */
    if (send_header(s.peer, DSI_REQUEST, DSI_DSITickle, 0, 0) != 0
            && ret == 0) {
        ret = 4;
    }

    pthread_join(thread, NULL);
    session_close(&s);
    return ret;
}

/*!
 * @brief Take a reply in three pieces, the second below the mark
 *
 * A socket reports readable below its mark once its buffer or the peer's
 * window is full. The pass takes what waits and returns, and the reply
 * ends whole once its last bytes arrive. The session is TCP, as a
 * server's is: FreeBSD 15's local sockets give a read below the mark
 * nothing. A server end that leaves Nagle's algorithm on holds a piece
 * written while the last is unacknowledged until the client's delayed
 * ACK, which can outlast a receive's poll, so the rest is awaited before
 * its receive, as the second piece is. A failed step says in the run's
 * log what the session held.
 *
 * @param[in] nagle  1 for a server end that leaves Nagle's algorithm on
 * @returns 0, or the number of the step that failed
 */
static int pass_below_the_mark(int nagle)
{
    char payload[3000];
    char got[sizeof(payload)];
    char peek[sizeof(payload)];
    const size_t first = 1000;
    const size_t second = 500;
    const size_t rest = sizeof(payload) - first - second;
    const int off = 0;
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    struct receive_call call;
    struct timespec written = { 0, 0 };
    struct timespec now;
    pthread_t thread;
    ssize_t waiting;
    unsigned short id = 0;
    long since = -1;
    int received = 0;
    int wrong = -1;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (!keeps_low_water_mark(s.server->fd)) {
        say_nothing_to_check("the socket refuses a receive low-water mark");
        session_close(&s);
        return 0;
    }

    if (nagle && setsockopt(s.peer, IPPROTO_TCP, TCP_NODELAY, &off,
                            sizeof(off)) != 0) {
        session_close(&s);
        return 1;
    }

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (char)(i * 17 + 9);
    }

    memset(&rx, 0, sizeof(rx));
    rx.data = got;
    rx.maxsize = sizeof(got);
    call.server = s.server;
    call.started = 0;
    call.result = -9;

    /* The second piece then waits below the mark the first leaves. */
    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0
            || send_reply_start(&s, id, sizeof(payload), payload, first) != 0
            || receive_all(s.server) != 0 || rx.size != first
            || socket_option(s.server->fd, SO_RCVLOWAT) <= (int) second) {
        ret = 2;
    } else if (write(s.peer, payload + first, second) != (ssize_t) second
               || !bytes_wait(s.server->fd, second)
               || pthread_create(&thread, NULL, receive_once, &call) != 0) {
        ret = 3;
    } else {
        if (receiver_result(&call, -9) != 0 || rx.size != first + second) {
            ret = 4;
        }

        /* The rest ends a receiver that waits in its read for the mark. */
        clock_gettime(CLOCK_MONOTONIC, &written);

        if (write(s.peer, payload + first + second, rest) != (ssize_t) rest
                && ret == 0) {
            ret = 5;
        }

        pthread_join(thread, NULL);

        if (ret == 0 && nagle && !bytes_wait(s.server->fd, rest)) {
            ret = 6;
        }

        if (ret == 0) {
            received = receive_all(s.server);

            for (size_t i = 0; i < rx.size && wrong < 0; i++) {
                if (got[i] != payload[i]) {
                    wrong = (int) i;
                }
            }

            if (received != 0 || afpc_dsi_call_done(s.server, &pending) != 1
                    || rx.size != sizeof(payload) || wrong >= 0) {
                ret = 6;
            }
        }

        clock_gettime(CLOCK_MONOTONIC, &now);
        since = (now.tv_sec - written.tv_sec) * 1000
                + (now.tv_nsec - written.tv_nsec) / 1000000;
    }

    if (ret != 0) {
        waiting = recv(s.server->fd, peek, sizeof(peek),
                       MSG_PEEK | MSG_DONTWAIT);
        printf("# below the mark%s, step %d: receive %d, request done %d, "
               "reply %u of %zu bytes, first wrong byte %d, %zd bytes "
               "waiting, mark %d, %ld ms after the rest's write\n",
               nagle ? " with Nagle on" : "", ret, received,
               afpc_dsi_call_done(s.server, &pending), rx.size,
               sizeof(payload), wrong, waiting < 0 ? 0 : waiting,
               socket_option(s.server->fd, SO_RCVLOWAT), since);
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A receive pass takes the bytes that wait below the mark
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pass_below_the_mark_takes_what_waits(void)
{
    return pass_below_the_mark(0);
}

/*!
 * @brief A receive pass takes the bytes that wait below the mark from a
 *        server that leaves Nagle's algorithm on
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pass_below_the_mark_with_nagle_on(void)
{
    return pass_below_the_mark(1);
}

/*! A read reply written on its own thread, as a peer sends it. */
struct reply_writer {
    int peer;
    unsigned short id;
    const char *payload;
    size_t len;
    size_t from; /*!< payload bytes the case wrote itself, with the header */
    int result;  /*!< 0 once the whole reply is written */
};

/*!
 * @brief Write a read reply: its header and payload, or the rest of a
 *        payload the case began
 *
 * @param[in,out] arg  the writer, whose result receives 0 or -1
 * @returns NULL
 */
static void *write_reply(void *arg)
{
    struct reply_writer *w = arg;
    size_t done = w->from;
    ssize_t n = 1;
    int rc = w->from > 0 ? 0
             : send_header(w->peer, DSI_REPLY, DSI_DSICommand, w->id,
                           (uint32_t) w->len);

    while (rc == 0 && done < w->len && n > 0) {
        n = write(w->peer, w->payload + done, w->len - done);

        if (n > 0) {
            done += (size_t) n;
        }
    }

    __atomic_store_n(&w->result, rc == 0 && done == w->len ? 0 : -1,
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief The socket holds back no more than half its receive buffer
 *
 * The peer's window admits no more than the receive buffer takes, so a
 * socket that held back for more would never report readable. With a
 * buffer of 32 KiB and most of a 256 KiB reply still to come, the mark is
 * half the buffer the socket reports, where the buffer stays as given.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_mark_stays_within_half_the_buffer(void)
{
    static char payload[262144];
    static char got[sizeof(payload)];
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    struct reply_writer writer;
    pthread_t thread;
    unsigned short id = 0;
    int size = 32768;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (!keeps_low_water_mark(s.server->fd)) {
        say_nothing_to_check("the socket refuses a receive low-water mark");
        session_close(&s);
        return 0;
    }

    if (setsockopt(s.server->fd, SOL_SOCKET, SO_RCVBUF, &size,
                   sizeof(size)) != 0) {
        session_close(&s);
        return 2;
    }

    size = socket_option(s.server->fd, SO_RCVBUF);

    /* A socket that keeps a larger buffer than it was given holds back
     * for a whole batch, which the buffer does not bound. */
    if (size / 2 >= 65536) {
        say_nothing_to_check("the receive buffer stays at 128 KiB or more");
        session_close(&s);
        return 0;
    }

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (char)(i * 3 + 2);
    }

    memset(&rx, 0, sizeof(rx));
    rx.data = got;
    rx.maxsize = sizeof(got);

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0) {
        session_close(&s);
        return 8;
    }

    writer.peer = s.peer;
    writer.id = id;
    writer.payload = payload;
    writer.len = sizeof(payload);
    writer.from = 0;
    writer.result = 1;

    if (pthread_create(&thread, NULL, write_reply, &writer) != 0) {
        session_close(&s);
        return 3;
    }

    if (!bytes_wait(s.server->fd, 1016) || afpc_dsi_recv(s.server) != 0
            || rx.size == 0) {
        ret = 4;
    } else if (socket_option(s.server->fd, SO_RCVBUF) != size) {
        /* macOS still sizes a buffer it was given, while bytes arrive. */
        say_nothing_to_check("the kernel resizes the receive buffer");
    } else if (socket_option(s.server->fd, SO_RCVLOWAT) != size / 2) {
        ret = 5;
    }

    for (int i = 0; i < 500 && rx.size < sizeof(payload); i++) {
        if (receive_all(s.server) != 0) {
            ret = ret ? ret : 6;
            break;
        }
    }

    if (rx.size < sizeof(payload)) {
        shutdown(s.server->fd, SHUT_RDWR);
    }

    pthread_join(thread, NULL);

    if (ret == 0 && (writer.result != 0
                     || afpc_dsi_call_done(s.server, &pending) != 1
                     || rx.size != sizeof(payload)
                     || memcmp(got, payload, sizeof(payload)) != 0)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief The socket holds back for 64 KiB of a long payload at most
 *
 * The loop takes a long payload while it arrives, a batch at a time: with
 * a receive buffer of 192 KiB or more and a megabyte still to come, the
 * mark is 64 KiB.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_long_payload_is_awaited_a_batch_at_a_time(void)
{
    static char payload[1024 * 1024];
    static char got[sizeof(payload)];
    const size_t first = 1000;
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    struct reply_writer writer;
    pthread_t thread;
    unsigned short id = 0;
    int size;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (!keeps_low_water_mark(s.server->fd)) {
        say_nothing_to_check("the socket refuses a receive low-water mark");
        session_close(&s);
        return 0;
    }

    size = large_receive_buffer(s.server->fd);

    if (size < 0) {
        session_close(&s);
        return 2;
    }

    /* A socket that keeps a buffer of two batches or less is bounded by
     * its half, which another case checks. */
    if (size / 2 <= 65536) {
        say_nothing_to_check("the receive buffer stays at 128 KiB or less");
        session_close(&s);
        return 0;
    }

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (char)(i * 7 + 5);
    }

    memset(&rx, 0, sizeof(rx));
    rx.data = got;
    rx.maxsize = sizeof(got);

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0
            || send_reply_start(&s, id, sizeof(payload), payload, first) != 0
            || receive_all(s.server) != 0 || rx.size != first) {
        session_close(&s);
        return 3;
    }

    if (socket_option(s.server->fd, SO_RCVLOWAT) != 65536) {
        ret = 4;
    }

    writer.peer = s.peer;
    writer.id = id;
    writer.payload = payload;
    writer.len = sizeof(payload);
    writer.from = first;
    writer.result = 1;

    if (pthread_create(&thread, NULL, write_reply, &writer) != 0) {
        session_close(&s);
        return 5;
    }

    for (int i = 0; i < 500 && rx.size < sizeof(payload); i++) {
        if (receive_all(s.server) != 0) {
            ret = ret ? ret : 6;
            break;
        }
    }

    if (rx.size < sizeof(payload)) {
        shutdown(s.server->fd, SHUT_RDWR);
    }

    pthread_join(thread, NULL);

    if (ret == 0 && (writer.result != 0
                     || afpc_dsi_call_done(s.server, &pending) != 1
                     || rx.size != sizeof(payload)
                     || memcmp(got, payload, sizeof(payload)) != 0)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A pass that took two batches of a payload leaves the socket
 *        reporting its first byte
 *
 * A peer that sends faster than the loop reads has its bytes waiting when
 * the loop is back, and holding back for more would only delay them. Once
 * 128 KiB of a 2 MiB reply wait, one pass takes them, and the socket holds
 * nothing back though the reply is not whole. A connection whose buffers
 * cannot hold that much at once has no such pass to check.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pass_of_two_batches_holds_nothing_back(void)
{
    static char payload[2 * 1024 * 1024];
    static char got[sizeof(payload)];
    const ssize_t two_batches = 2 * 65536;
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    struct reply_writer writer;
    pthread_t thread;
    unsigned short id = 0;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (!keeps_low_water_mark(s.server->fd)) {
        say_nothing_to_check("the socket refuses a receive low-water mark");
        session_close(&s);
        return 0;
    }

    large_receive_buffer(s.server->fd);

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (char)(i * 5 + 1);
    }

    memset(&rx, 0, sizeof(rx));
    rx.data = got;
    rx.maxsize = sizeof(got);

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0) {
        session_close(&s);
        return 8;
    }

    writer.peer = s.peer;
    writer.id = id;
    writer.payload = payload;
    writer.len = sizeof(payload);
    writer.from = 0;
    writer.result = 1;

    if (pthread_create(&thread, NULL, write_reply, &writer) != 0) {
        session_close(&s);
        return 2;
    }

    /* The header and two batches wait before the first pass. */
    if (bytes_wait(s.server->fd, (size_t) two_batches + 16)) {
        if (afpc_dsi_recv(s.server) != 0) {
            ret = 3;
        } else if (rx.size < (unsigned int) two_batches) {
            ret = 4;
        } else if (rx.size < sizeof(payload)
                   && socket_option(s.server->fd, SO_RCVLOWAT) != 1) {
            ret = 5;
        }
    } else {
        say_nothing_to_check("the connection never holds two batches");
    }

    /* The rest, which also ends the writer. */
    for (int i = 0; i < 500 && rx.size < sizeof(payload); i++) {
        if (receive_all(s.server) != 0) {
            ret = ret ? ret : 6;
            break;
        }
    }

    if (rx.size < sizeof(payload)) {
        shutdown(s.server->fd, SHUT_RDWR);
    }

    pthread_join(thread, NULL);

    if (ret == 0 && (writer.result != 0
                     || afpc_dsi_call_done(s.server, &pending) != 1
                     || rx.size != sizeof(payload)
                     || memcmp(got, payload, sizeof(payload)) != 0)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief An FPGetUserInfo reply's IDs are read as its bitmap packs them
 *
 * afpd puts each ID the bitmap names after it, the user's first; a reply
 * without an ID asked for or named fails and leaves the caller's IDs.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_user_info_reads_the_ids(void)
{
    static const unsigned char user[] = {
        0, kFPGetUserInfo_USER_ID, 0, 0, 0x03, 0xe8
    };
    static const unsigned char group[] = {
        0, kFPGetUserInfo_PRI_GROUPID, 0, 0, 0x03, 0xe9
    };
    static const unsigned char both[] = {
        0, kFPGetUserInfo_USER_ID | kFPGetUserInfo_PRI_GROUPID,
        0, 0, 0x03, 0xe8, 0, 0, 0x03, 0xe9
    };
    static const unsigned char no_id[] = { 0, kFPGetUserInfo_USER_ID };
    static const unsigned char one_id[] = {
        0, kFPGetUserInfo_USER_ID | kFPGetUserInfo_PRI_GROUPID, 0, 0, 0x03, 0xe8
    };
    struct session s;
    struct user_info u;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (limit_reads(s.peer) != 0) {
        ret = 2;
    } else if (answer_user_info(&s, kFPGetUserInfo_USER_ID, user,
                                sizeof(user), &u) != 0
               || u.result != 0 || u.uid != 1000 || u.gid != 7) {
        ret = 3;
    } else if (answer_user_info(&s, kFPGetUserInfo_PRI_GROUPID, group,
                                sizeof(group), &u) != 0
               || u.result != 0 || u.uid != 7 || u.gid != 1001) {
        ret = 4;
    } else if (answer_user_info(&s, kFPGetUserInfo_USER_ID
                                | kFPGetUserInfo_PRI_GROUPID, both,
                                sizeof(both), &u) != 0
               || u.result != 0 || u.uid != 1000 || u.gid != 1001) {
        ret = 5;
    } else if (answer_user_info(&s, kFPGetUserInfo_USER_ID, no_id,
                                sizeof(no_id), &u) != 0
               || u.result == 0 || u.uid != 7 || u.gid != 7) {
        ret = 6;
    } else if (answer_user_info(&s, kFPGetUserInfo_USER_ID
                                | kFPGetUserInfo_PRI_GROUPID, one_id,
                                sizeof(one_id), &u) != 0
               || u.result == 0 || u.uid != 7 || u.gid != 7) {
        ret = 7;
    } else if (answer_user_info(&s, kFPGetUserInfo_USER_ID, group,
                                sizeof(group), &u) != 0
               || u.result == 0 || u.uid != 7 || u.gid != 7) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A frame the write cuts short restarts the clock at the short return,
 *        goes on held, then ends its hold and its connection
 *
 * A send timeout on the client's socket stops a write the peer does not
 * read, partway through its frame. The log tells of the end, and the
 * client's receiver sees it before the peer closes anything.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_cut_frame_ends_the_connection(void)
{
    static char data[1U << 20];
    static char got[65536];
    struct session s;
    struct volume_write w;
    struct timeval send_limit = { 0, 200000 };
    struct timeval read_limit = { 2, 0 };
    int small = 4096;
    ssize_t n;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    __atomic_store_n(&logged_send_end, 0, __ATOMIC_RELAXED);
    s.server->hold_frames = 1;
    record_pieces(1);
    arm_piece_clock();

    if (nodelay_on(s.server->fd) != 0
            || setsockopt(s.server->fd, SOL_SOCKET, SO_SNDBUF, &small,
                          sizeof(small)) != 0
            || setsockopt(s.peer, SOL_SOCKET, SO_RCVBUF, &small,
                          sizeof(small)) != 0
            || setsockopt(s.server->fd, SOL_SOCKET, SO_SNDTIMEO,
                          &send_limit, sizeof(send_limit)) != 0
            || setsockopt(s.peer, SOL_SOCKET, SO_RCVTIMEO, &read_limit,
                          sizeof(read_limit)) != 0
            || start_write(&s, &w, data, sizeof(data)) != 0) {
        record_pieces(0);
        session_close(&s);
        return 2;
    }

    for (int i = 0; i < 500 && !__atomic_load_n(&w.done, __ATOMIC_ACQUIRE);
            i++) {
        sleep_ms(10);
    }

    record_pieces(0);

    if (!__atomic_load_n(&w.done, __ATOMIC_ACQUIRE)) {
        ret = 3;
    } else if (w.result != AFP_NEVER_LEFT) {
        ret = 4;
    } else if (holding(s.server->fd)) {
        ret = 5;
    } else if (!__atomic_load_n(&logged_send_end, __ATOMIC_ACQUIRE)) {
        ret = 6;
    } else if (afpc_dsi_recv(s.server) != -1) {
        ret = 7;
    } else {
        struct timespec first;
        struct timespec restarted;
#ifdef FRAME_HOLD
        const int want = 1;
#else
        const int want = 0;
#endif
        ring_restarted(s.server, &restarted);
        /* The sends after the short return ran held, the last one failing. */
        ret = piece_count < 2 ? 9 : 0;

        for (unsigned int i = 1; ret == 0 && i < piece_count; i++) {
            ret = piece_held[i] != want ? 9 : 0;
        }

        if (ret == 0 && (piece_clock_reading(&first) != 0
                         || !later_than(&restarted, &first))) {
            ret = 10;
        }
    }

    /* The peer reads what the write sent, then the connection's end. */
    do {
        n = recv(s.peer, got, sizeof(got), 0);
    } while (ret == 0 && n > 0);

    if (ret == 0 && n != 0) {
        ret = 8;
    }

    end_write(&s, &w, ret != 0);
    session_close(&s);
    return ret;
}

/*!
 * @brief Write data through a session's volume, the test answering as the
 *        server
 *
 * @param[in]  s     the session
 * @param[in]  data  the data
 * @param[in]  len   its bytes
 * @param[out] got   receives the frame's parameters and data, 64 bytes
 *                   more than the data
 * @returns 0, or the number of the step that failed
 */
static int write_whole(const struct session *s, char *data, size_t len,
                       char *got)
{
    struct volume_write w;
    struct dsi_header head;
    uint64_t written = hton64(len);
    int ret = 0;

    if (start_write(s, &w, data, len) != 0) {
        return 1;
    }

    if (recv(s->peer, &head, sizeof(head), MSG_WAITALL)
            != (ssize_t) sizeof(head)
            || ntohl(head.length) > len + 64
            || recv_whole(s->peer, got, ntohl(head.length)) != 0) {
        ret = 2;
    } else if (send_frame(s->peer, DSI_REPLY, DSI_DSIWrite,
                          ntohs(head.requestid), &written,
                          sizeof(written)) != 0
               || receive_until_done(s, &w) != 0) {
        ret = 3;
    }

    if (!end_write(s, &w, ret != 0) && ret == 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief Write a frame, recording whether each send runs held and its bytes,
 *        and check the record and the bytes the peer got
 *
 * A held frame holds every send, or where ending the hold sends nothing all
 * but the last.
 *
 * @param[in]  s      the session
 * @param[in]  data   the data
 * @param[in]  len    its bytes
 * @param[out] got    receives the frame's parameters and data
 * @param[in]  held   1 where the frame holds
 * @param[in]  lens   each send's bytes
 * @param[in]  sends  the sends the frame takes
 * @returns 0, or the number of the step that failed
 */
static int write_recorded(const struct session *s, char *data, size_t len,
                          char *got, int held, const size_t *lens,
                          unsigned int sends)
{
    int ret;
    record_pieces(1);
    ret = write_whole(s, data, len, got) != 0 ? 1 : 0;
    record_pieces(0);

    if (ret == 0 && piece_count != sends) {
        ret = 2;
    }

    for (unsigned int i = 0; ret == 0 && i < sends; i++) {
#ifdef FRAME_HOLD
        int want = held && (FRAME_HELD_TO_LAST || i + 1 < sends);
#else
        int want = 0;
        (void) held;
#endif

        if (piece_held[i] != want || piece_len[i] != lens[i]) {
            ret = 3;
        }
    }

    if (ret == 0 && holding(s->server->fd)) {
        ret = 4;
    } else if (ret == 0 && memcmp(got + 20, data, len) != 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A frame past 64 KiB holds its partial segments to its end where its
 *        connection holds, in sends of a MiB past the head at most
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_long_frame_holds_to_its_end(void)
{
    static char data[3U << 20];
    static char got[sizeof(data) + 64];
    /* The DSI header and FPWriteExt's 20 bytes; whole MiBs of data leave
     * those 36 bytes past the frame's last 64 KiB boundary */
    const size_t head = 16 + 20;
    const size_t mib = 1U << 20;
#if defined(FRAME_HOLD) && !FRAME_HELD_TO_LAST
    const size_t one[] = { mib, head };
    const size_t three[] = { head + mib, mib, mib - head, head };
#else
    const size_t one[] = { head + mib };
    const size_t three[] = { head + mib, mib, mib };
#endif
    const size_t unheld[] = { head + mib };
    struct session s;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    fill_indexed(data, sizeof(data));

    if (hold_ready(&s) != 0) {
        ret = 2;
    }

    if (ret == 0) {
        int rc = write_recorded(&s, data, mib, got, 1, one,
                                sizeof(one) / sizeof(one[0]));
        ret = rc != 0 ? 10 + rc : 0;
    }

    if (ret == 0) {
        int rc = write_recorded(&s, data, 3 * mib, got, 1, three,
                                sizeof(three) / sizeof(three[0]));
        ret = rc != 0 ? 20 + rc : 0;
    }

    if (ret == 0) {
        int rc;
        s.server->hold_frames = 0;
        rc = write_recorded(&s, data, mib, got, 0, unheld, 1);
        ret = rc != 0 ? 30 + rc : 0;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A frame of one piece holds nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_short_frame_holds_nothing(void)
{
    static char data[4096];
    static char got[sizeof(data) + 64];
    struct session s;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    s.server->hold_frames = 1;
    record_pieces(1);

    if (nodelay_on(s.server->fd) != 0
            || write_whole(&s, data, sizeof(data), got) != 0) {
        ret = 2;
    }

    record_pieces(0);

    if (ret == 0 && (piece_count != 1 || piece_held[0]
                     || holding(s.server->fd))) {
        ret = 3;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Under TCP_NOPUSH a send buffer with no room beside a held tail holds
 *        no frame; elsewhere its size does not decide
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_hold_follows_send_buffer_room(void)
{
    /* Below the low-water mark's room beside a held tail */
    int small = 2048;
#if defined(FRAME_HOLD_NEEDS_ROOM) || !defined(FRAME_HOLD)
    const int holds = 0;
#else
    const int holds = 1;
#endif
    struct session s;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (setsockopt(s.server->fd, SOL_SOCKET, SO_SNDBUF, &small,
                   sizeof(small)) != 0) {
        ret = 2;
    } else if (afpc_dsi_may_hold(s.server->fd) != holds) {
        ret = 3;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A connect stores whether its connection's frames hold
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_connect_stores_its_hold(void)
{
#ifdef FRAME_HOLD
    const int holds = 1;
#else
    const int holds = 0;
#endif
    struct listener l;
    struct session s;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    if (__atomic_load_n(&s.server->hold_frames, __ATOMIC_RELAXED) != holds) {
        ret = 2;
    }

    listed_session_close(&s, &l);
    return ret;
}

/*!
 * @brief A failed send ends its connection wherever part of the frame may
 *        be queued
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_failed_send_ends_where_part_may_be_queued(void)
{
    int ret = 0;

    if (!afpc_dsi_failed_send_ends_connection(0, EACCES)) {
        ret = 1;
    } else if (!afpc_dsi_failed_send_ends_connection(0, ENOBUFS)) {
        ret = 2;
    } else if (!afpc_dsi_failed_send_ends_connection(16, EAGAIN)) {
        ret = 3;
    } else if (afpc_dsi_failed_send_ends_connection(0, EAGAIN)) {
        ret = 4;
    } else if (afpc_dsi_failed_send_ends_connection(16, EPIPE)) {
        ret = 5;
    } else if (afpc_dsi_failed_send_ends_connection(16, ECONNRESET)) {
        ret = 6;
    }

    return ret;
}

/* A sender's thread, with a header set up before the thread starts. */
struct prepared_sender {
    struct afp_server *server;
    struct dsi_header header;
    int result;
    int replies;
};

/*!
 * @brief Send a header set up before, and wait for its reply
 *
 * @param[in,out] arg  the sender, whose result receives the send's
 * @returns NULL
 */
static void *send_prepared(void *arg)
{
    struct prepared_sender *p = arg;
    p->result = afpc_dsi_send_with_reply(p->server, (char *) &p->header,
                                         sizeof(p->header), afpGetVolParms,
                                         &p->replies, record_reply, NULL);
    return NULL;
}

/*!
 * @brief A request carries an ID of its own connection's sequence
 *
 * A connect restarts the IDs of a server without a replay cache. A header
 * set up before the connect, as by a sender the connect overtook, still
 * goes out with an ID of the new sequence, which no later request takes.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_request_takes_its_connections_id(void)
{
    struct session s;
    struct prepared_sender sender;
    struct dsi_call earlier;
    struct dsi_header sent;
    pthread_t thread;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    /* The connection's sequence has gone past the first ID. */
    if (ask(&s, &earlier, afpGetVolParms, NULL, NULL, &id) != 0
            || send_header(s.peer, DSI_REPLY, DSI_DSICommand, id, 0) != 0
            || receive_all(s.server) != 0
            || afpc_dsi_call_wait(s.server, &earlier) != 0
            || ask(&s, &earlier, afpGetVolParms, NULL, NULL, &id) != 0
            || id != 2 || send_header(s.peer, DSI_REPLY, DSI_DSICommand, id, 0)
            != 0 || receive_all(s.server) != 0
            || afpc_dsi_call_wait(s.server, &earlier) != 0) {
        session_close(&s);
        return 2;
    }

    sender.server = s.server;
    sender.result = 1;
    sender.replies = 0;
    afpc_dsi_setup_header(s.server, &sender.header, DSI_DSICommand);
    /* A connect starts the next connection and restarts the IDs. */
    afpc_dsi_next_generation(s.server);

    if (pthread_create(&thread, NULL, send_prepared, &sender) != 0) {
        session_close(&s);
        return 3;
    }

    if (read(s.peer, &sent, sizeof(sent)) != (ssize_t) sizeof(sent)) {
        ret = 4;
    } else if (ntohs(sent.requestid) != 1) {
        ret = 5;
    } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, 1, 0) != 0
               || receive_all(s.server) != 0) {
        ret = 6;
    }

    /* The disconnect frees a sender whose reply did not come. */
    if (ret != 0) {
        loop_disconnect(s.server);
    }

    pthread_join(thread, NULL);

    if (ret == 0 && (sender.result != 0 || sender.replies != 1)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Tell whether a byte waits at the server's end of a session
 *
 * @param[in] peer  the server's end
 * @returns 1 when one does, 0 otherwise
 */
static int frame_waits(int peer)
{
    char byte;
    return recv(peer, &byte, 1, MSG_PEEK | MSG_DONTWAIT) == 1;
}

/*!
 * @brief Wait until a sender waits for a place, or its frame or result comes
 *
 * @param[in] s       the session
 * @param[in] sender  the sender
 * @param[in] waits   the ring's waits for a place before the sender's
 * @returns 0 once it waits for a place, -1 when it did not
 */
static int await_place_wait(const struct session *s,
                            const struct sender *sender, uint64_t waits)
{
    while (ring_place_waits(s->server) == waits) {
        if (frame_waits(s->peer)
                || __atomic_load_n(&sender->sent, __ATOMIC_ACQUIRE) != 1) {
            return -1;
        }

        sleep_ms(1);
    }

    return frame_waits(s->peer) ? -1 : 0;
}

/*!
 * @brief A send waits for a place in a full ring, and goes at a reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_send_waits_for_a_place(void)
{
    static const unsigned int caches[] = { 2, 4 };
    int ret = 0;

    for (size_t c = 0; ret == 0 && c < sizeof(caches) / sizeof(caches[0]);
            c++) {
        const unsigned int places = caches[c];
        struct session s;
        struct sender sender;
        struct dsi_call calls[4];
        struct dsi_header sent;
        unsigned short ids[4];
        pthread_t thread;
        unsigned int out = 0;

        if (session_open(&s, 4096) != 0) {
            return 1;
        }

        if (open_with_cache(&s, 0, 1, places) != 0
                || ring_length(s.server) != places) {
            ret = 2;
        }

        while (ret == 0 && out < places) {
            if (ask(&s, &calls[out], afpGetVolParms, NULL, NULL, &ids[out])
                    != 0) {
                ret = 3;
            } else {
                out++;
            }
        }

        if (ret == 0 && ring_out(s.server) != places) {
            ret = 4;
        }

        if (ret != 0) {
            session_close(&s);
            break;
        }

        if (start_sender(&sender, &thread, s.server, DSI_REPLY_WAIT) != 0) {
            session_close(&s);
            return 5;
        }

        if (await_place_wait(&s, &sender, 0) != 0
                || ring_out(s.server) != places) {
            ret = 6;
        } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, ids[0], 0)
                   != 0 || receive_all(s.server) != 0
                   || afpc_dsi_call_wait(s.server, &calls[0]) != 0) {
            ret = 7;
        } else if (take_request(s.peer, &sent) != 0
                   || ntohs(sent.requestid) != ids[places - 1] + 1) {
            ret = 8;
        } else if (ring_out(s.server) != places) {
            ret = 9;
        }

        for (unsigned int i = 1; ret == 0 && i < places; i++) {
            if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, ids[i], 0)
                    != 0) {
                ret = 10;
            }
        }

        if (ret == 0 && (send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                                     ntohs(sent.requestid), 0) != 0
                         || receive_all(s.server) != 0)) {
            ret = 11;
        }

        /* The end frees a sender a failed step left waiting. */
        if (ret != 0) {
            loop_disconnect(s.server);
        }

        pthread_join(thread, NULL);

        if (ret == 0 && (sender.sent != 0 || sender.result != 0
                         || ring_out(s.server) != 0
                         || ring_place_waits(s.server) != 1)) {
            ret = 12;
        }

        session_close(&s);
    }

    return ret;
}

/*!
 * @brief The ring's length is the replay cache the session's open names
 *
 * Each open that leaves DSI_RING_MAX follows one that took a smaller length.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ring_length_follows_the_replay_cache(void)
{
    static const struct {
        int options;
        uint32_t cache;
        unsigned int length;
        unsigned char cached;
    } opens[] = {
        { 1, 2, 2, 1 },
        { 1, 0, DSI_RING_MAX, 1 },
        { 1, 4, 4, 1 },
        { 1, DSI_RING_MAX + 1, DSI_RING_MAX, 1 },
        { 1, 2, 2, 1 },
        { 0, 0, DSI_RING_MAX, 0 },
    };
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    for (size_t i = 0; ret == 0 && i < sizeof(opens) / sizeof(opens[0]);
            i++) {
        unsigned char cached;

        if (open_with_cache(&s, 0, opens[i].options, opens[i].cache) != 0) {
            ret = 2;
            break;
        }

        pthread_mutex_lock(&s.server->ring.lock);
        cached = s.server->supports_replay_cache;
        pthread_mutex_unlock(&s.server->ring.lock);

        if (ring_length(s.server) != opens[i].length
                || cached != opens[i].cached) {
            printf("# open %zu: length %u, cache flag %u\n", i,
                   ring_length(s.server), (unsigned int) cached);
            ret = 3;
        }
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A given-up request keeps its slot until its reply, which fills nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_given_up_slot_stays_until_its_reply(void)
{
    struct session s;
    struct sender sender;
    struct dsi_call late;
    struct dsi_header sent;
    pthread_t thread;
    unsigned short late_id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (open_with_cache(&s, 0, 1, 1) != 0 || ring_length(s.server) != 1
            || ask(&s, &late, afpGetVolParms, &replies, record_reply,
                   &late_id) != 0) {
        session_close(&s);
        return 2;
    }

    afpc_dsi_call_give_up(s.server, &late);

    if (ring_out(s.server) != 1) {
        session_close(&s);
        return 3;
    }

    if (start_sender(&sender, &thread, s.server, DSI_REPLY_WAIT) != 0) {
        session_close(&s);
        return 4;
    }

    if (await_place_wait(&s, &sender, 0) != 0
            || ring_out(s.server) != 1) {
        ret = 5;
    } else if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, late_id, "abcd",
                          4) != 0 || receive_all(s.server) != 0) {
        ret = 6;
    } else if (replies != 0 || take_request(s.peer, &sent) != 0) {
        ret = 7;
    } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                           ntohs(sent.requestid), 0) != 0
               || receive_all(s.server) != 0) {
        ret = 8;
    }

    /* The end frees a sender a failed step left waiting. */
    if (ret != 0) {
        loop_disconnect(s.server);
    }

    pthread_join(thread, NULL);

    if (ret == 0 && (sender.sent != 0 || sender.result != 0
                     || sender.replies != 1 || replies != 0
                     || ring_out(s.server) != 0)) {
        ret = 9;
    }

    session_close(&s);
    return ret;
}

/* A give-up on a thread of its own. */
struct giver {
    struct afp_server *server;
    struct dsi_call *call;
    int begun;  /*!< 1 once a pass's hook has made its thread */
    int done;   /*!< 1 once the give-up has returned */
    int waited; /*!< 1 once a pass's hook saw it wait on the slot */
    pthread_t thread;
};

/*!
 * @brief Give a call up, and tell the case once the give-up has returned
 *
 * @param[in,out] arg  the giver, whose done it sets under points_lock
 * @returns NULL
 */
static void *give_up_and_tell(void *arg)
{
    struct giver *g = arg;
    afpc_dsi_call_give_up(g->server, g->call);
    pthread_mutex_lock(&points_lock);
    g->done = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief Wait until a flag set under points_lock is set
 *
 * @param[in] flag  the flag
 * @returns 0 once it is, -1 at the dead wait
 */
static int await_flag(const int *flag)
{
    struct timespec dead;
    int waited = 0;
    int set;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!*flag && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    set = *flag;
    pthread_mutex_unlock(&points_lock);
    return set ? 0 : -1;
}

/*!
 * @brief Give a call up while the loop holds its reply's handler
 *
 * @param[in] end  1 to end the connection while the give-up waits
 * @returns 0, or the number of the step that failed
 */
static int give_up_in_a_held_pass(int end)
{
    struct session s;
    struct listener l;
    struct loop_hold h;
    struct giver g;
    struct dsi_call call;
    struct dsi_header sent;
    struct dsi_header answer;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    memset(&h, 0, sizeof(h));
    pthread_mutex_init(&h.lock, NULL);
    pthread_cond_init(&h.cond, NULL);
    mark_connected(s.server);

    if (ring_ask(s.server, &call, afpGetVolParms, DSI_REPLY_WAIT,
                 hold_the_loop, &h) != 0
            || take_request(s.peer, &sent) != 0) {
        ret = 2;
    } else {
        answer = dsi_header_of(DSI_REPLY, DSI_DSICommand,
                               ntohs(sent.requestid), 0);
        answer.return_code.error_code = (int) htonl(42);

        if (write(s.peer, &answer, sizeof(answer))
                != (ssize_t) sizeof(answer)
                || await_held_loop(&h) != 0) {
            ret = 3;
        }
    }

    if (ret == 0) {
        const unsigned int waits = point_count(AFPC_POINT_PASS_WAIT);
        memset(&g, 0, sizeof(g));
        g.server = s.server;
        g.call = &call;

        if (pthread_create(&g.thread, NULL, give_up_and_tell, &g) != 0) {
            ret = 4;
        } else {
            /* The giver waits on the slot while the pass holds the call; the
             * end takes the ring's lock only once it waits. */
            if (point_await(AFPC_POINT_PASS_WAIT, waits + 1) != 0) {
                ret = 5;
            } else if (end) {
                afpc_dsi_end_ring(s.server,
                                  afp_server_connection_generation(s.server),
                                  -EIO);
            }

            release_loop(&h);
            pthread_join(g.thread, NULL);

            if (ret == 0 && (call.done != 1 || call.result != 42)) {
                ret = 6;
            }
        }
    }

    /* A step that failed leaves no handler holding the loop; the removal's
     * end fails a call it left waiting. */
    release_loop(&h);
    listed_session_close(&s, &l);
    pthread_cond_destroy(&h.cond);
    pthread_mutex_destroy(&h.lock);
    return ret;
}

/*!
 * @brief A give-up waits for the pass filling its call with the reply's result
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_give_up_waits_for_the_pass_filling_it(void)
{
    return give_up_in_a_held_pass(0);
}

/*!
 * @brief The end of a connection fails every waiting call with EIO
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_end_fails_every_waiting_call(void)
{
    struct session s;
    struct dsi_call first;
    struct dsi_call second;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    forget_log();

    if (ring_ask(s.server, &first, afpGetVolParms, DSI_REPLY_WAIT, NULL,
                 NULL) != 0
            || ring_ask(s.server, NULL, afpLogout, DSI_REPLY_WAIT, NULL, NULL)
            != 0
            || ring_ask(s.server, &second, afpGetVolParms, DSI_REPLY_WAIT,
                        NULL, NULL) != 0
            || ring_out(s.server) != 3) {
        session_close(&s);
        return 2;
    }

    loop_disconnect(s.server);

    if (afpc_dsi_call_wait(s.server, &first) != -EIO
            || afpc_dsi_call_wait(s.server, &second) != -EIO) {
        ret = 3;
    } else if (ring_out(s.server) != 0 || unanswered_lines(NULL, 0) != 0) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A reply cut short as its connection ends fails its request with EIO
 *
 * The end lands while the pass that meets the close holds the reply's slot.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reply_cut_short_as_its_connection_ends_fails(void)
{
    struct session s;
    struct dsi_call call;
    struct dsi_header head;
    unsigned short id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &call, afpGetVolParms, &replies, record_reply, &id) != 0) {
        session_close(&s);
        return 2;
    }

    head = dsi_header_of(DSI_REPLY, DSI_DSICommand, id, 100);

    if (write(s.peer, &head, sizeof(head)) != (ssize_t) sizeof(head)
            || write(s.peer, "0123456789", 10) != 10) {
        ret = 3;
    } else {
        close(s.peer);
        s.peer = -1;
        pthread_mutex_lock(&log_lock);
        end_at_cut = s.server;
        pthread_mutex_unlock(&log_lock);

        if (receive_all(s.server) != -1) {
            ret = 4;
        } else if (!afpc_dsi_call_done(s.server, &call)) {
            ret = 5;
        } else if (afpc_dsi_call_wait(s.server, &call) != -EIO
                   || replies != 0) {
            ret = 6;
        }
    }

    pthread_mutex_lock(&log_lock);
    end_at_cut = NULL;
    pthread_mutex_unlock(&log_lock);
    session_close(&s);
    return ret;
}

/*!
 * @brief A silent head is given up while connecting, then the connection ends
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_connecting_head_is_given_up(void)
{
    struct session s;
    struct listener l;
    struct dsi_call head;
    struct dsi_call behind;
    struct dsi_watch watch;
    struct dsi_header sent;
    struct timespec sent_at;
    struct timespec given_up_at;
    char line[256];
    char expected[256];
    unsigned short head_id;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    snprintf(s.server->server_name_printable,
             sizeof(s.server->server_name_printable), "ring");
    forget_log();

    if (ring_ask(s.server, &head, afpGetVolParms, DSI_REPLY_WAIT, NULL,
                 NULL) != 0
            || take_request(s.peer, &sent) != 0) {
        listed_session_close(&s, &l);
        return 2;
    }

    head_id = ntohs(sent.requestid);
    ring_restarted(s.server, &sent_at);

    if (ring_ask(s.server, &behind, afpGetVolParms, DSI_REPLY_WAIT, NULL,
                 NULL) != 0) {
        loop_disconnect(s.server);
        afpc_dsi_call_wait(s.server, &head);
        listed_session_close(&s, &l);
        return 3;
    }

    /* Each expiry falls due only as the case moves the clock back. */
    ring_backdate(s.server, DSI_REPLY_WAIT);
    signal_main_thread();

    if (afpc_dsi_call_wait(s.server, &head) != ETIMEDOUT) {
        ret = 4;
    } else {
        ring_restarted(s.server, &given_up_at);
        await_unanswered_lines(1);
        snprintf(expected, sizeof(expected),
                 "Server 'ring': request %u (%s) unanswered for 120 s; "
                 "the request is given up", (unsigned int) head_id,
                 afp_get_command_name(afpGetVolParms));
        afpc_dsi_watch(s.server, &watch);

        if (unanswered_lines(line, sizeof(line)) != 1
                || strcmp(line, expected) != 0) {
            printf("# expected \"%s\", logged \"%s\"\n", expected, line);
            ret = 5;
        } else if (!later_than(&given_up_at, &sent_at)
                   || __atomic_load_n(&s.server->connect_state,
                                      __ATOMIC_ACQUIRE)
                   != SERVER_STATE_CONNECTING || !watch.live
                   || !watch.head || watch.called
                   || watch.requestid != head_id || ring_out(s.server) != 2
                   || afpc_dsi_call_done(s.server, &behind) != 0) {
            ret = 6;
        }
    }

    if (ret == 0) {
        ring_backdate(s.server, DSI_REPLY_WAIT);
        signal_main_thread();
    }

    if (ret == 0 && afpc_dsi_call_wait(s.server, &behind) != ETIMEDOUT) {
        ret = 7;
    } else if (ret == 0) {
        ring_await_disconnected(s.server);
        await_unanswered_lines(2);
        snprintf(expected, sizeof(expected),
                 "Server 'ring': request %u (%s) unanswered for 120 s; "
                 "the connection ends", (unsigned int) head_id,
                 afp_get_command_name(afpGetVolParms));

        if (unanswered_lines(line, sizeof(line)) != 2
                || strcmp(line, expected) != 0 || ring_out(s.server) != 0) {
            printf("# expected \"%s\", logged \"%s\"\n", expected, line);
            ret = 8;
        }
    }

    /* The removal's end fails a call a failed step left waiting. */
    listed_session_close(&s, &l);
    return ret;
}

/* A half-close on its own thread. */
struct half_closer {
    struct afp_server *server;
    int done;   /*!< 1 once the half-close has returned */
    int ended;  /*!< whether the connection it shut had ended by then */
};

/*!
 * @brief Half-close a session's connection, as its logout's end does
 *
 * @param[in,out] arg  the half-closer
 * @returns NULL
 */
static void *half_close(void *arg)
{
    struct half_closer *h = arg;
    unsigned int generation = afp_server_connection_generation(h->server);
    afpc_dsi_half_close(h->server);
    h->ended = ring_ended(h->server, generation);
    __atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Half-close a listed session's connection, which the server then ends
 *
 * @param[in] close_session  1 to send DSICloseSession before the close, as
 *                           afpd does, 0 to close alone
 * @returns 0, or the number of the step that failed
 */
static int half_close_until_the_end(int close_session)
{
    struct session s;
    struct listener l;
    struct half_closer h;
    struct dsi_watch watch;
    struct timespec before;
    struct timespec shut_at;
    pthread_t thread;
    char line[256];
    char byte;
    unsigned int warnings;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    mark_connected(s.server);
    h.server = s.server;
    h.done = 0;
    h.ended = 0;
    forget_log();
    ring_restarted(s.server, &before);
    await_time_after(&before);
    afpc_dsi_watch(s.server, &watch);

    if (watch.due || pthread_create(&thread, NULL, half_close, &h) != 0) {
        listed_session_close(&s, &l);
        return 2;
    }

    /* The mark is set before the shutdown sends the stream's end. */
    if (recv(s.peer, &byte, 1, 0) != 0) {
        ret = 3;
    }

    afpc_dsi_watch(s.server, &watch);
    ring_restarted(s.server, &shut_at);

    if (ret == 0 && (!watch.half_closed || watch.head || !watch.due
                     || watch.seconds != DSI_REPLY_WAIT
                     || __atomic_load_n(&h.done, __ATOMIC_ACQUIRE))) {
        ret = 4;
    } else if (ret == 0 && !later_than(&shut_at, &before)) {
        ret = 5;
    }

    /* afpd sends DSICloseSession before its close, and the pass that reads it
     * ends the connection: the close then waits for that end. */
    if (ret == 0 && close_session
            && send_header(s.peer, DSI_REQUEST, DSI_DSICloseSession, 1, 0)
            != 0) {
        ret = 6;
    }

    while (ret == 0 && close_session
            && !__atomic_load_n(&h.done, __ATOMIC_ACQUIRE)) {
        sleep_ms(1);
    }

    close(s.peer);
    s.peer = -1;
    pthread_join(thread, NULL);

    if (ret == 0 && !h.ended) {
        ret = 7;
    } else if (ret == 0) {
        ring_await_disconnected(s.server);
        pthread_mutex_lock(&log_lock);
        warnings = logged_warnings;
        snprintf(line, sizeof(line), "%s", last_warning);
        pthread_mutex_unlock(&log_lock);

        if (warnings != 0) {
            printf("# %u lines at LOG_WARNING or above, the last \"%s\"\n",
                   warnings, line);
            ret = 8;
        }
    }

    if (ret == 0) {
        afpc_dsi_watch(s.server, &watch);

        if (watch.due) {
            ret = 9;
        } else {
            (void) afpc_dsi_next_generation(s.server);
            afpc_dsi_watch(s.server, &watch);
            ret = watch.due ? 10 : 0;
        }
    }

    s.server->address = NULL;
    afp_server_remove(s.server);
    listener_close(&l);
    return ret;
}

/*!
 * @brief A half-close waits for the end of the connection it shut
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_half_close_waits_for_the_end(void)
{
    struct session s;
    struct dsi_watch watch;
    int ret = half_close_until_the_end(0);

    if (ret == 0) {
        ret = half_close_until_the_end(1);

        if (ret != 0) {
            printf("# the server sent DSICloseSession before its close\n");
        }
    }

    if (ret != 0) {
        return ret;
    }

    if (session_open(&s, 4096) != 0) {
        return 11;
    }

    close(s.server->fd);
    s.server->fd = -1;
    afpc_dsi_half_close(s.server);
    afpc_dsi_watch(s.server, &watch);

    if (watch.half_closed) {
        ret = 12;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A reply that answers no request is dropped, with one line at INFO
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reply_of_no_slot_is_dropped_at_info(void)
{
    struct session s;
    struct dsi_call pending;
    unsigned short id = 0;
    char line[256];
    int replies = 0;
    int level;
    unsigned int lines;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    snprintf(s.server->server_name_printable,
             sizeof(s.server->server_name_printable), "ring");
    forget_log();

    if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, 77, "abcd", 4) != 0
            || receive_all(s.server) != 0) {
        session_close(&s);
        return 2;
    }

    pthread_mutex_lock(&log_lock);
    lines = logged_no_slot;
    level = no_slot_level;
    snprintf(line, sizeof(line), "%s", last_no_slot);
    pthread_mutex_unlock(&log_lock);

    if (lines != 1 || level != LOG_INFO
            || strcmp(line, "Server 'ring': a reply of ID 77 answers no "
                      "request; dropped") != 0) {
        printf("# %u lines at level %d, the last \"%s\"\n", lines, level,
               line);
        ret = 3;
    } else if (s.server->stats.runt_packets != 1 || s.server->data_read != 0) {
        ret = 4;
    } else if (ask(&s, &pending, afpGetVolParms, &replies, record_reply, &id)
               != 0
               || send_header(s.peer, DSI_REPLY, DSI_DSICommand, id, 0) != 0
               || receive_all(s.server) != 0
               || afpc_dsi_call_wait(s.server, &pending) != 0
               || replies != 1) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Any reply restarts the connection's clock, a tickle does not
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_any_reply_restarts_the_clock(void)
{
    struct session s;
    struct dsi_call head;
    struct dsi_call behind;
    struct dsi_watch before;
    struct dsi_watch after;
    struct timespec restarted;
    char payload[5000];
    unsigned short head_id = 0;
    unsigned short behind_id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &head, afpGetVolParms, NULL, NULL, &head_id) != 0
            || ask(&s, &behind, afpGetVolParms, NULL, NULL, &behind_id)
            != 0) {
        session_close(&s);
        return 2;
    }

    ring_restarted(s.server, &restarted);
    await_time_after(&restarted);
    afpc_dsi_watch(s.server, &before);

    if (!before.due || before.requestid != head_id
            || send_frame(s.peer, DSI_REQUEST, DSI_DSITickle, 9, NULL, 0) != 0
            || receive_all(s.server) != 0) {
        ret = 3;
        goto out;
    }

    afpc_dsi_watch(s.server, &after);

    if (later_than(&after.deadline, &before.deadline)) {
        ret = 4;
        goto out;
    }

    if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, behind_id, 0) != 0
            || receive_all(s.server) != 0
            || afpc_dsi_call_wait(s.server, &behind) != 0) {
        ret = 5;
        goto out;
    }

    afpc_dsi_watch(s.server, &after);

    if (after.requestid != head_id
            || !later_than(&after.deadline, &before.deadline)) {
        ret = 6;
        goto out;
    }

    ring_restarted(s.server, &restarted);
    await_time_after(&restarted);
    before = after;

    if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, 999, 0) != 0
            || receive_all(s.server) != 0) {
        ret = 7;
        goto out;
    }

    afpc_dsi_watch(s.server, &after);

    if (!later_than(&after.deadline, &before.deadline)) {
        ret = 8;
        goto out;
    }

    /* The header's pass restarts the clock; the drain's passes take the
     * payload, which comes after. */
    memset(payload, 'p', sizeof(payload));

    if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, 998, sizeof(payload))
            != 0 || receive_all(s.server) != 0) {
        ret = 9;
        goto out;
    }

    ring_restarted(s.server, &restarted);
    await_time_after(&restarted);
    afpc_dsi_watch(s.server, &before);

    if (write(s.peer, payload, sizeof(payload)) != (ssize_t) sizeof(payload)
            || receive_all(s.server) != 0) {
        ret = 10;
        goto out;
    }

    afpc_dsi_watch(s.server, &after);

    if (s.server->data_read != 0
            || !later_than(&after.deadline, &before.deadline)) {
        ret = 11;
    }

out:
    session_close(&s);
    return ret;
}

/* A long write sent on its own thread through the call interface. */
struct long_write {
    struct afp_server *server;
    struct dsi_call call;
    const char *data;
    size_t len;
    int replies;
    int sent;     /*!< the send's result, 1 until it returns */
};

/* A long write's data, past a system's socket buffers: its send blocks part
 * way, and a kernel that takes it whole leaves a case nothing to check. */
static char long_frame[16U * 1024U * 1024U];

/*!
 * @brief Send an FPWriteExt frame of a long write, as a fork's write does
 *
 * @param[in,out] arg  the long write, whose sent receives the send's result
 * @returns NULL
 */
static void *send_long_write(void *arg)
{
    struct long_write *w = arg;
    unsigned char head[sizeof(struct dsi_header) + 20];
    struct dsi_header header;
    struct dsi_outgoing out;
    afpc_dsi_setup_header(w->server, &header, DSI_DSIWrite);
    header.return_code.data_offset = htonl(20);
    memcpy(head, &header, sizeof(header));
    memset(head + sizeof(header), 0, 20);
    head[sizeof(header)] = afpWriteExt;
    memset(&out, 0, sizeof(out));
    out.head = (char *) head;
    out.head_len = sizeof(head);
    out.data = w->data;
    out.data_len = w->len;
    out.command = afpWriteExt;
    out.wait = DSI_REPLY_WAIT;
    out.other = &w->replies;
    out.reply_handler = record_reply;
    __atomic_store_n(&w->sent, afpc_dsi_call_send(w->server, &w->call, &out),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Start a long write's thread
 *
 * @param[out] w       receives the write
 * @param[out] thread  receives its thread
 * @param[in]  server  the server
 * @param[in]  data    its data
 * @param[in]  len     bytes of data
 * @returns 0, or -1 when the thread does not start
 */
static int start_long_write(struct long_write *w, pthread_t *thread,
                            struct afp_server *server, const char *data,
                            size_t len)
{
    w->server = server;
    w->data = data;
    w->len = len;
    w->replies = 0;
    w->sent = 1;
    return pthread_create(thread, NULL, send_long_write, w) == 0 ? 0 : -1;
}

/*!
 * @brief Wait until a long write's send has returned, 10 s at most
 *
 * @param[in] w  the write
 * @returns the send's result, or 1 while it has not returned
 */
static int await_long_write(const struct long_write *w)
{
    for (int ms = 0; ms < 10000
            && __atomic_load_n(&w->sent, __ATOMIC_ACQUIRE) == 1; ms++) {
        sleep_ms(1);
    }

    return __atomic_load_n(&w->sent, __ATOMIC_ACQUIRE);
}

/*!
 * @brief A frame past 64 KiB restarts the clock only while it leads the ring
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_long_frame_restarts_the_clock_at_the_head(void)
{
    /* The frame that waits behind the head. */
    const size_t behind = 256U * 1024U;
    struct session s;
    struct dsi_call head;
    struct long_write first;
    struct long_write second;
    struct dsi_header sent;
    struct timespec head_restart;
    struct timespec restarted;
    pthread_t first_thread;
    pthread_t second_thread;
    unsigned short head_id = 0;
    int started = 0;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (limit_reads(s.peer) != 0
            || ask(&s, &head, afpGetVolParms, NULL, NULL, &head_id) != 0) {
        session_close(&s);
        return 2;
    }

    ring_restarted(s.server, &head_restart);

    if (start_long_write(&first, &first_thread, s.server, long_frame,
                         behind) != 0) {
        session_close(&s);
        return 3;
    }

    started = 1;

    /* The server reads the whole frame; it waits behind the head. */
    if (take_request(s.peer, &sent) != 0 || await_long_write(&first) != 0) {
        ret = 4;
        goto out;
    }

    ring_restarted(s.server, &restarted);

    if (later_than(&restarted, &head_restart)) {
        ret = 5;
        goto out;
    }

    if (send_header(s.peer, DSI_REPLY, DSI_DSICommand, head_id, 0) != 0
            || receive_all(s.server) != 0
            || afpc_dsi_call_wait(s.server, &head) != 0) {
        ret = 6;
        goto out;
    }

    ring_restarted(s.server, &restarted);

    if (!later_than(&restarted, &head_restart)) {
        ret = 7;
        goto out;
    }

    if (send_header(s.peer, DSI_REPLY, DSI_DSIWrite,
                    ntohs(sent.requestid), 0) != 0
            || receive_all(s.server) != 0
            || afpc_dsi_call_wait(s.server, &first.call) != 0
            || first.replies != 1) {
        ret = 8;
        goto out;
    }

    /* An empty ring's slot restarts the clock as the frame starts, so only
     * the send path restarts it after the reading at the first send. */
    arm_piece_clock();

    if (start_long_write(&second, &second_thread, s.server, long_frame,
                         sizeof(long_frame)) != 0) {
        ret = 9;
        goto out;
    }

    started = 2;

    if (take_request(s.peer, &sent) != 0 || await_long_write(&second) != 0) {
        ret = 10;
        goto out;
    }

    ring_restarted(s.server, &restarted);

    if (piece_clock_reading(&head_restart) != 0
            || !later_than(&restarted, &head_restart)) {
        ret = 11;
    }

out:

    /* The end fails a call a failed step left, and the blocked write. */
    if (ret != 0 || started > 1) {
        loop_disconnect(s.server);
    }

    if (started > 0) {
        pthread_join(first_thread, NULL);
    }

    if (started > 1) {
        pthread_join(second_thread, NULL);
    }

    if (ret != 0 && first.sent == 0) {
        afpc_dsi_call_wait(s.server, &first.call);
    }

    if (started > 1 && second.sent == 0) {
        afpc_dsi_call_wait(s.server, &second.call);
    }

    session_close(&s);
    return ret;
}

/*! A connection generation's step on a thread of its own. */
struct generation_step {
    struct afp_server *server;
    int done;  /*!< 1 once the step has returned */
};

/*!
 * @brief Step a server's connection generation, as a connect does
 *
 * @param[in,out] arg  the step, marked done when it returns
 * @returns NULL
 */
static void *step_generation(void *arg)
{
    struct generation_step *g = arg;
    (void) afpc_dsi_next_generation(g->server);
    __atomic_store_n(&g->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Tell whether a generation's step waits for a lock the caller holds
 *
 * @param[in] server  the server
 * @param[in] lock    the lock, held, which the call lets go
 * @returns 1 when the step waited for the lock, 0 when it did not, -1 when
 *          its thread cannot start
 */
static int step_waits_for(struct afp_server *server, pthread_mutex_t *lock)
{
    struct generation_step g = { server, 0 };
    pthread_t thread;
    int waited;

    if (pthread_create(&thread, NULL, step_generation, &g) != 0) {
        pthread_mutex_unlock(lock);
        return -1;
    }

    sleep_ms(100);
    waited = !__atomic_load_n(&g.done, __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(lock);
    pthread_join(thread, NULL);
    return waited;
}

/*!
 * @brief A connection generation's step takes the wire lock and the state lock
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_generation_step_takes_both_locks(void)
{
    struct session s;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    pthread_mutex_lock(&s.server->send_mutex);

    if (step_waits_for(s.server, &s.server->send_mutex) != 1) {
        ret = 2;
    } else {
        pthread_mutex_lock(&s.server->ring.lock);

        if (step_waits_for(s.server, &s.server->ring.lock) != 1) {
            ret = 3;
        }
    }

    session_close(&s);
    return ret;
}

/*! A move of three of the longest names, on its own thread. */
struct longest_move {
    struct afp_volume volume;
    char name[AFPC_MAX_NAME_BYTES];  /*!< the longest name a path holds */
    int result;  /*!< the move's, 1 until it returns */
};

/*!
 * @brief Move a file of the longest name into a folder of that name
 *
 * @param[in,out] arg  the move, whose result receives afp_moveandrename()'s
 * @returns NULL
 */
static void *move_longest(void *arg)
{
    struct longest_move *m = arg;
    __atomic_store_n(&m->result,
                     afp_moveandrename(&m->volume, AFP_ROOT_DID, AFP_ROOT_DID,
                                       m->name, m->name, m->name),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief A move of three of the longest names leaves in one frame
 *
 * FPMoveAndRename's parameters and three UTF-8 paths of a 7-byte header and
 * AFPC_MAX_NAME_BYTES - 1 bytes are the longest frame a builder writes.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_longest_move_leaves_whole(void)
{
    const uint32_t length = 12U + 3U * (7U + AFPC_MAX_NAME_BYTES - 1U);
    unsigned char request[4096];
    struct session s;
    struct longest_move m;
    struct dsi_header head;
    pthread_t thread;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(&m, 0, sizeof(m));
    m.volume.server = s.server;
    m.volume.path_encoding = kFPUTF8Name;
    memset(m.name, 'n', sizeof(m.name) - 1);
    m.result = 1;

    if (pthread_create(&thread, NULL, move_longest, &m) != 0) {
        session_close(&s);
        return 2;
    }

    while (__atomic_load_n(&m.result, __ATOMIC_ACQUIRE) == 1
            && !frame_waits(s.peer)) {
        sleep_ms(1);
    }

    if (!frame_waits(s.peer)) {
        ret = 3;
    } else if (recv_whole(s.peer, &head, sizeof(head)) != 0
               || ntohl(head.length) != length
               || recv_whole(s.peer, request, length) != 0
               || request[0] != afpMoveAndRename) {
        ret = 4;
    } else if (send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                           ntohs(head.requestid), 0) != 0
               || receive_all(s.server) != 0) {
        ret = 5;
    }

    /* The end fails a move a failed step left waiting. */
    if (ret != 0) {
        loop_disconnect(s.server);
    }

    pthread_join(thread, NULL);

    if (ret == 0 && m.result != 0) {
        ret = 6;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A sender that holds a place and no turn fills a ring of one place
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_held_place_fills_the_ring(void)
{
    struct session s;
    struct sender senders[2];
    struct dsi_header sent;
    pthread_t threads[2];
    int started = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (open_with_cache(&s, 0, 1, 1) != 0 || ring_length(s.server) != 1
            || limit_reads(s.peer) != 0) {
        session_close(&s);
        return 2;
    }

    memset(senders, 0, sizeof(senders));
    /* Another sender's frame is being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (start_sender(&senders[0], &threads[0], s.server, DSI_REPLY_WAIT)
            != 0) {
        ret = 3;
    } else {
        started = 1;
        ring_await_reserved(s.server, 1);

        if (start_sender(&senders[1], &threads[1], s.server, DSI_REPLY_WAIT)
                != 0) {
            ret = 4;
        } else {
            started = 2;

            while (ring_place_waits(s.server) == 0
                    && ring_reserved(s.server) < 2) {
                sleep_ms(1);
            }

            if (ring_place_waits(s.server) != 1
                    || ring_reserved(s.server) != 1) {
                ret = 5;
            }
        }
    }

    pthread_mutex_unlock(&s.server->send_mutex);

    for (int i = 0; ret == 0 && i < 2; i++) {
        if (take_request(s.peer, &sent) != 0
                || send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                               ntohs(sent.requestid), 0) != 0
                || receive_all(s.server) != 0) {
            ret = 6;
        }
    }

    /* The end frees a sender a failed step left waiting. */
    if (ret != 0) {
        loop_disconnect(s.server);
    }

    for (int i = 0; i < started; i++) {
        pthread_join(threads[i], NULL);
    }

    if (ret == 0 && (senders[0].result != 0 || senders[1].result != 0)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A wait for a place ends at its connection's end
 *
 * The end leaves the one slot to the pass in its handler: the ring stays full.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_place_wait_ends_with_its_connection(void)
{
    struct session s;
    struct loop_hold h;
    struct receive_call receiver;
    struct sender sender;
    struct dsi_call held;
    pthread_t receiving;
    pthread_t sending;
    unsigned short id = 0;
    int started = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(&h, 0, sizeof(h));
    pthread_mutex_init(&h.lock, NULL);
    pthread_cond_init(&h.cond, NULL);
    receiver.server = s.server;
    receiver.started = 0;
    receiver.result = 1;

    if (open_with_cache(&s, 0, 1, 1) != 0 || ring_length(s.server) != 1
            || ask(&s, &held, afpGetVolParms, &h, hold_the_loop, &id) != 0
            || send_header(s.peer, DSI_REPLY, DSI_DSICommand, id, 0) != 0) {
        ret = 2;
    } else if (pthread_create(&receiving, NULL, receive_once, &receiver)
               != 0) {
        ret = 3;
    } else {
        started = 1;

        if (await_held_loop(&h) != 0
                || start_sender(&sender, &sending, s.server,
                                DSI_REPLY_WAIT) != 0) {
            ret = 4;
        } else {
            started = 2;
            ring_await_place_waits(s.server, 1);
            afpc_dsi_end_ring(s.server,
                              afp_server_connection_generation(s.server),
                              -EIO);

            while (__atomic_load_n(&sender.sent, __ATOMIC_ACQUIRE) == 1) {
                sleep_ms(1);
            }

            if (sender.sent != AFP_NEVER_LEFT || ring_out(s.server) != 1) {
                ret = 5;
            }
        }
    }

    release_loop(&h);

    if (started > 0) {
        pthread_join(receiving, NULL);
    }

    if (started > 1) {
        pthread_join(sending, NULL);
    }

    if (ret == 0 && (receiver.result != 0
                     || afpc_dsi_call_wait(s.server, &held) != 0)) {
        ret = 6;
    }

    session_close(&s);
    pthread_cond_destroy(&h.cond);
    pthread_mutex_destroy(&h.lock);
    return ret;
}

/* A sender tied to a session that is not the current one. */
struct tied_sender {
    struct sender sender;
    int tied;  /*!< 1 once the thread holds its tie */
    int go;    /*!< set to let the request go */
};

/*!
 * @brief Send a request tied to a fork of a session that is not the current one
 *
 * @param[in,out] arg  the tied sender
 * @returns NULL
 */
static void *send_tied(void *arg)
{
    struct tied_sender *t = arg;
    const struct afp_server *server = t->sender.server;
    (void) afpc_dsi_fork(server, afp_server_session_generation(server) + 1,
                         9);
    __atomic_store_n(&t->tied, 1, __ATOMIC_RELEASE);

    while (!__atomic_load_n(&t->go, __ATOMIC_ACQUIRE)) {
        sleep_ms(1);
    }

    return send_and_wait(&t->sender);
}

/*!
 * @brief Start a tied sender's thread
 *
 * @param[out] t       receives the sender
 * @param[out] thread  receives its thread
 * @param[in]  server  the server it sends to
 * @param[in]  go      1 to send at once, 0 to wait for the case
 * @returns 0, or -1 when the thread does not start
 */
static int start_tied_sender(struct tied_sender *t, pthread_t *thread,
                             struct afp_server *server, int go)
{
    t->sender.server = server;
    t->sender.wait = DSI_REPLY_WAIT;
    t->sender.sent = 1;
    t->sender.result = 1;
    t->sender.replies = 0;
    t->tied = 0;
    t->go = go;
    return pthread_create(thread, NULL, send_tied, t) == 0 ? 0 : -1;
}

/*!
 * @brief A frame refused at the wire lock gives its place back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refused_frame_gives_its_place_back(void)
{
    struct session s;
    struct tied_sender tied;
    struct sender behind;
    struct dsi_header sent;
    pthread_t threads[2];
    int started = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (open_with_cache(&s, 0, 1, 1) != 0 || ring_length(s.server) != 1
            || limit_reads(s.peer) != 0) {
        session_close(&s);
        return 2;
    }

    memset(&tied, 0, sizeof(tied));
    memset(&behind, 0, sizeof(behind));
    /* Another sender's frame is being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (start_tied_sender(&tied, &threads[0], s.server, 1) != 0) {
        ret = 3;
    } else {
        started = 1;
        ring_await_reserved(s.server, 1);

        if (start_sender(&behind, &threads[1], s.server, DSI_REPLY_WAIT)
                != 0) {
            ret = 4;
        } else {
            started = 2;
            ring_await_place_waits(s.server, 1);
        }
    }

    pthread_mutex_unlock(&s.server->send_mutex);

    if (ret == 0) {
        while (__atomic_load_n(&tied.sender.sent, __ATOMIC_ACQUIRE) == 1) {
            sleep_ms(1);
        }

        if (tied.sender.sent != AFP_NEVER_LEFT) {
            ret = 5;
        } else if (take_request(s.peer, &sent) != 0
                   || send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                                  ntohs(sent.requestid), 0) != 0
                   || receive_all(s.server) != 0) {
            ret = 6;
        }
    }

    /* The end frees a sender a failed step left waiting. */
    if (ret != 0) {
        loop_disconnect(s.server);
    }

    for (int i = 0; i < started; i++) {
        pthread_join(threads[i], NULL);
    }

    if (ret == 0 && (behind.sent != 0 || behind.result != 0
                     || behind.replies != 1)) {
        ret = 7;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A request held at the wire lock as its connection ends fails unsent
 *
 * No connect has replaced the connection.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_request_of_an_ended_connection_fails_unsent(void)
{
    struct session s;
    struct sender sender;
    pthread_t thread;
    uint64_t tail;
    unsigned short last;
    char byte;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    last = s.server->lastrequestid;
    tail = ring_tail(s.server);
    /* Another sender's frame is being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (start_sender(&sender, &thread, s.server, DSI_REPLY_WAIT) != 0) {
        pthread_mutex_unlock(&s.server->send_mutex);
        session_close(&s);
        return 2;
    }

    ring_await_reserved(s.server, 1);
    afpc_dsi_end_ring(s.server, afp_server_connection_generation(s.server),
                      -EIO);
    pthread_mutex_unlock(&s.server->send_mutex);

    while (__atomic_load_n(&sender.sent, __ATOMIC_ACQUIRE) == 1) {
        sleep_ms(1);
    }

    /* The next end frees a sender whose frame left on the ended connection. */
    if (sender.sent == 0) {
        afp_server_next_connection_generation(s.server);
        afpc_dsi_end_ring(s.server,
                          afp_server_connection_generation(s.server), -EIO);
    }

    pthread_join(thread, NULL);

    if (sender.sent != AFP_NEVER_LEFT || sender.result != AFP_NEVER_LEFT) {
        ret = 3;
    } else if (ring_reserved(s.server) != 0 || ring_tail(s.server) != tail
               || s.server->lastrequestid != last) {
        ret = 4;
    } else if (recv(s.peer, &byte, 1, MSG_DONTWAIT) != -1) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A request into an idle ring restarts the clock as it takes its slot
 *
 * The connection is full: no byte of the write can restart the clock.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_idle_ring_request_restarts_the_clock(void)
{
    struct session s;
    struct sender sender;
    struct timespec before;
    struct timespec restarted;
    pthread_t thread;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (fill_connection(s.server->fd) != 0) {
        session_close(&s);
        return 2;
    }

    ring_restarted(s.server, &before);
    await_time_after(&before);

    if (start_sender(&sender, &thread, s.server, DSI_REPLY_WAIT) != 0) {
        session_close(&s);
        return 3;
    }

    ring_await_out(s.server, 1);
    ring_restarted(s.server, &restarted);

    if (!later_than(&restarted, &before)) {
        ret = 4;
    }

    /* The end shuts the connection, which fails the waiting write. */
    loop_disconnect(s.server);
    pthread_join(thread, NULL);
    session_close(&s);
    return ret;
}

/*!
 * @brief A frame holds the wire lock while its send waits, and leaves whole
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_frame_holds_the_wire_lock_to_its_end(void)
{
    struct session s;
    struct long_write w;
    struct dsi_header sent;
    struct pollfd begun;
    pthread_t thread;
    int ret = 0;

    if (tcp_session_open(&s) != 0) {
        return 1;
    }

    if (limit_reads(s.peer) != 0
            || start_long_write(&w, &thread, s.server, long_frame,
                                sizeof(long_frame)) != 0) {
        session_close(&s);
        return 2;
    }

    begun.fd = s.peer;
    begun.events = POLLIN;

    /* 128 KiB read, the frame's send still waits. */
    if (poll(&begun, 1, 10000) != 1
            || recv_whole(s.peer, &sent, sizeof(sent)) != 0
            || take_bytes(s.peer, 2U * 64U * 1024U) != 0) {
        ret = 3;
    } else if (pthread_mutex_trylock(&s.server->send_mutex) == 0) {
        int written;
        pthread_mutex_unlock(&s.server->send_mutex);
        written = await_long_write(&w);

        if (written != 0) {
            ret = written == 1 ? 4 : 5;
        } else {
            say_nothing_to_check("the kernel took the whole frame");
        }
    }

    /* The end fails the blocked write. */
    loop_disconnect(s.server);
    pthread_join(thread, NULL);

    if (w.sent == 0) {
        afpc_dsi_call_wait(s.server, &w.call);
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief An attention's message is read off the loop's thread
 *
 * The FPGetSrvrMsg that reads it waits for a reply only the loop reads.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_attention_message_is_read_off_the_loop(void)
{
    /* FPGetSrvrMsg's answer: a server message, no bitmap, no text */
    static const unsigned char message[5] = { 0, AFPMESG_SERVER, 0, 0, 0 };
    struct session s;
    struct listener l;
    struct dsi_call later;
    struct dsi_header sent;
    unsigned char request[64] = { 0 };
    uint16_t flags = htons(AFPATTN_MESG);
    int asked = 0;
    int ret = 0;

    if (listed_session_open(&s, &l) != 0) {
        return 1;
    }

    mark_connected(s.server);

    if (limit_reads(s.peer) != 0
            || send_frame(s.peer, DSI_REQUEST, DSI_DSIAttention, 1, &flags,
                          sizeof(flags)) != 0) {
        ret = 2;
    } else if (recv_whole(s.peer, &sent, sizeof(sent)) != 0
               || ntohl(sent.length) > sizeof(request)
               || recv_whole(s.peer, request, ntohl(sent.length)) != 0
               || request[0] != afpGetSrvrMsg
               || send_frame(s.peer, DSI_REPLY, DSI_DSICommand,
                             ntohs(sent.requestid), message,
                             sizeof(message)) != 0) {
        ret = 3;
    } else if (ring_ask(s.server, &later, afpGetVolParms, DSI_REPLY_WAIT,
                        NULL, NULL) != 0) {
        ret = 4;
    } else {
        asked = 1;

        if (take_request(s.peer, &sent) != 0
                || send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                               ntohs(sent.requestid), 0) != 0
                || afpc_dsi_call_wait(s.server, &later) != 0) {
            ret = 5;
        }
    }

    /* The end fails a call a failed step left waiting. */
    if (ret != 0) {
        loop_disconnect(s.server);

        if (asked) {
            afpc_dsi_call_wait(s.server, &later);
        }
    }

    listed_session_close(&s, &l);
    return ret;
}

/*!
 * @brief A give-up waits through the end for the pass filling its call
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_give_up_waits_through_the_end(void)
{
    return give_up_in_a_held_pass(1);
}

/*!
 * @brief A fork's tie stays on the thread that set it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_fork_tie_stays_on_its_thread(void)
{
    struct session s;
    struct tied_sender tied;
    struct dsi_call own;
    pthread_t thread;
    unsigned short id = 0;
    char byte;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (start_tied_sender(&tied, &thread, s.server, 0) != 0) {
        session_close(&s);
        return 2;
    }

    while (!__atomic_load_n(&tied.tied, __ATOMIC_ACQUIRE)) {
        sleep_ms(1);
    }

    if (ask(&s, &own, afpGetVolParms, NULL, NULL, &id) != 0
            || send_header(s.peer, DSI_REPLY, DSI_DSICommand, id, 0) != 0
            || receive_all(s.server) != 0
            || afpc_dsi_call_wait(s.server, &own) != 0) {
        ret = 3;
    }

    __atomic_store_n(&tied.go, 1, __ATOMIC_RELEASE);

    while (__atomic_load_n(&tied.sender.sent, __ATOMIC_ACQUIRE) == 1) {
        sleep_ms(1);
    }

    if (ret == 0 && tied.sender.sent != AFP_NEVER_LEFT) {
        ret = 4;
    } else if (ret == 0 && recv(s.peer, &byte, 1, MSG_DONTWAIT) != -1) {
        ret = 5;
    }

    /* The end frees a request that left untied. */
    if (tied.sender.sent == 0) {
        loop_disconnect(s.server);
    }

    pthread_join(thread, NULL);
    session_close(&s);
    return ret;
}

/*!
 * @brief The rest of a reply whose request ends mid-reply is dropped quietly
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reply_ended_between_passes_is_dropped(void)
{
    struct session s;
    struct dsi_call call;
    struct dsi_header head;
    char payload[100];
    unsigned short id = 0;
    int replies = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    forget_log();
    memset(payload, 'p', sizeof(payload));

    if (ask(&s, &call, afpGetVolParms, &replies, record_reply, &id) != 0) {
        session_close(&s);
        return 2;
    }

    head = dsi_header_of(DSI_REPLY, DSI_DSICommand, id, sizeof(payload));

    if (write(s.peer, &head, sizeof(head)) != (ssize_t) sizeof(head)
            || write(s.peer, payload, 10) != 10
            || receive_all(s.server) != 0) {
        ret = 3;
    } else if (afpc_dsi_end_ring(s.server,
                                 afp_server_connection_generation(s.server),
                                 -EIO) != 1
               || afpc_dsi_call_wait(s.server, &call) != -EIO) {
        ret = 4;
    } else if (write(s.peer, payload + 10, sizeof(payload) - 10)
               != (ssize_t)(sizeof(payload) - 10)
               || receive_all(s.server) != 0) {
        ret = 5;
    } else if (s.server->stats.runt_packets != 0 || no_slot_lines() != 0) {
        ret = 6;
    } else if (ring_slot_state(s.server, call.turn) != DSI_SLOT_FREE) {
        ret = 7;
    } else if (replies != 0 || s.server->data_read != 0) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Begin a give-up in a pass that holds its slot, until the giver waits
 *
 * @param[in,out] context  the giver, whose thread the call starts
 */
static void give_up_during_the_pass(void *context)
{
    struct giver *g = context;
    const unsigned int waits = point_count(AFPC_POINT_PASS_WAIT);

    if (pthread_create(&g->thread, NULL, give_up_and_tell, g) == 0) {
        g->begun = 1;
        g->waited = point_await(AFPC_POINT_PASS_WAIT, waits + 1) == 0;
    }
}

/*!
 * @brief A give-up goes on at the exit of a pass that is not its reply's last
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_give_up_goes_on_after_a_pass(void)
{
    struct session s;
    struct giver g;
    struct dsi_call pending;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    if (ask(&s, &pending, afpReadExt, NULL, NULL, &id) != 0) {
        session_close(&s);
        return 2;
    }

    memset(&g, 0, sizeof(g));
    g.server = s.server;
    g.call = &pending;
    pthread_mutex_lock(&log_lock);
    at_no_buffer = give_up_during_the_pass;
    no_buffer_context = &g;
    pthread_mutex_unlock(&log_lock);

    if (send_frame(s.peer, DSI_REPLY, DSI_DSICommand, id, "wxyz", 4) != 0) {
        ret = 3;
    } else if (receive_all(s.server) != -1 || !g.waited) {
        ret = 4;
    } else if (await_flag(&g.done) != 0) {
        ret = 5;
    } else if (afpc_dsi_call_done(s.server, &pending) != 0
               || ring_out(s.server) != 1 || ring_called(s.server) != 0) {
        ret = 6;
    }

    pthread_mutex_lock(&log_lock);
    at_no_buffer = NULL;
    pthread_mutex_unlock(&log_lock);
    /* The end wakes a giver a failed step left waiting. */
    afpc_dsi_end_ring(s.server, afp_server_connection_generation(s.server),
                      -EIO);

    if (g.begun) {
        pthread_join(g.thread, NULL);
    }

    session_close(&s);
    return ret;
}

/*! A wait for a call's result on a thread of its own. */
struct waiter {
    struct afp_server *server;
    struct dsi_call *call;
    int result;  /*!< the wait's, 1 until it returns */
};

/*!
 * @brief Wait for a call's result, as its owner does
 *
 * @param[in,out] arg  the waiter, whose result receives the wait's
 * @returns NULL
 */
static void *wait_for_call(void *arg)
{
    struct waiter *w = arg;
    __atomic_store_n(&w->result, afpc_dsi_call_wait(w->server, w->call),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief A wait goes on through the end of an older connection
 *
 * The older end wakes every slot's waiters, this call's owner among them.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_wait_goes_on_through_an_older_end(void)
{
    struct session s;
    struct dsi_call next;
    struct waiter w;
    pthread_t thread;
    unsigned int ended;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    ended = afp_server_connection_generation(s.server);
    afp_server_next_connection_generation(s.server);
    w.server = s.server;
    w.call = &next;
    w.result = 1;

    if (ask(&s, &next, afpGetVolParms, NULL, NULL, &id) != 0) {
        session_close(&s);
        return 2;
    }

    if (pthread_create(&thread, NULL, wait_for_call, &w) != 0) {
        session_close(&s);
        return 3;
    }

    /* The owner waits on its slot when the older connection ends. */
    sleep_ms(100);
    afpc_dsi_end_ring(s.server, ended, -EIO);
    sleep_ms(100);

    if (__atomic_load_n(&w.result, __ATOMIC_ACQUIRE) != 1) {
        ret = 4;
    }

    afpc_dsi_end_ring(s.server, afp_server_connection_generation(s.server),
                      -EIO);
    pthread_join(thread, NULL);

    if (ret == 0 && w.result != -EIO) {
        ret = 5;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A read's waiter wakes once, at done, and the status counts the wake
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_read_waiter_wakes_once_at_done(void)
{
    static char got[3 * 1024];
    char part[1024];
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    struct dsi_header head;
    struct waiter w;
    pthread_t thread;
    unsigned int waits = point_count(AFPC_POINT_CALL_WAIT);
    unsigned int wakes = 0;
    uint64_t returns = 0;
    unsigned short id = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(&rx, 0, sizeof(rx));
    rx.data = got;
    rx.maxsize = sizeof(got);
    memset(part, 'r', sizeof(part));
    w.server = s.server;
    w.call = &pending;
    w.result = 1;

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0
            || pthread_create(&thread, NULL, wait_for_call, &w) != 0) {
        session_close(&s);
        return 2;
    }

    head = dsi_header_of(DSI_REPLY, DSI_DSICommand, id, sizeof(got));

    if (point_await(AFPC_POINT_CALL_WAIT, waits + 1) != 0) {
        ret = 3;
    } else {
        /* The wakes made: one return of the waiter can follow several. */
        wakes = point_count(AFPC_POINT_SLOT_WAKE);
        pthread_mutex_lock(&s.server->ring.lock);
        returns = s.server->ring.call_wakes;
        pthread_mutex_unlock(&s.server->ring.lock);

        if (write(s.peer, &head, sizeof(head)) != (ssize_t) sizeof(head)
                || afpc_dsi_recv(s.server) != 0) {
            ret = 4;
        }

        for (int i = 0; ret == 0 && i < 3; i++) {
            if (write(s.peer, part, sizeof(part)) != (ssize_t) sizeof(part)
                    || afpc_dsi_recv(s.server) != 0) {
                ret = 5;
            }
        }
    }

    /* The end frees a waiter a failed step left. */
    if (ret != 0) {
        afpc_dsi_end_ring(s.server, afp_server_connection_generation(s.server),
                          -EIO);
    }

    pthread_join(thread, NULL);

    if (ret == 0 && (w.result != 0 || rx.size != sizeof(got))) {
        ret = 6;
    } else if (ret == 0 && point_count(AFPC_POINT_SLOT_WAKE) - wakes != 1) {
        ret = 7;
    } else if (ret == 0 && s.server->ring.call_wakes == returns) {
        ret = 8;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A give-up in a read's last pass returns after that pass completes it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_give_up_during_a_reads_last_pass_returns(void)
{
    static char got[2 * 1024];
    char part[1024];
    struct session s;
    struct dsi_call pending;
    struct afp_rx_buffer rx;
    struct dsi_header head;
    struct receive_call receiver;
    struct giver g;
    pthread_t receiving;
    unsigned int pass_waits = point_count(AFPC_POINT_PASS_WAIT);
    unsigned short id = 0;
    int started = 0;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    memset(&rx, 0, sizeof(rx));
    rx.data = got;
    rx.maxsize = sizeof(got);
    memset(part, 'r', sizeof(part));
    memset(&g, 0, sizeof(g));
    g.server = s.server;
    g.call = &pending;
    receiver.server = s.server;
    receiver.started = 0;
    receiver.result = -9;

    if (ask(&s, &pending, afpReadExt, &rx, NULL, &id) != 0) {
        session_close(&s);
        return 2;
    }

    head = dsi_header_of(DSI_REPLY, DSI_DSICommand, id, sizeof(got));

    if (write(s.peer, &head, sizeof(head)) != (ssize_t) sizeof(head)
            || afpc_dsi_recv(s.server) != 0
            || write(s.peer, part, sizeof(part)) != (ssize_t) sizeof(part)
            || afpc_dsi_recv(s.server) != 0) {
        ret = 3;
    } else {
        hold_read_pass(1);

        if (write(s.peer, part, sizeof(part)) != (ssize_t) sizeof(part)
                || pthread_create(&receiving, NULL, receive_once, &receiver)
                != 0) {
            ret = 4;
        } else {
            started = 1;

            if (point_await(AFPC_POINT_READ_PASS, 0) != 0) {
                ret = 5;
            } else if (pthread_create(&g.thread, NULL, give_up_and_tell, &g)
                       != 0) {
                ret = 6;
            } else {
                started = 2;

                if (point_await(AFPC_POINT_PASS_WAIT, pass_waits + 1) != 0) {
                    ret = 7;
                }
            }
        }
    }

    hold_read_pass(0);

    if (started > 0) {
        pthread_join(receiving, NULL);
    }

    if (started > 1) {
        if (await_flag(&g.done) != 0) {
            return 8;
        }

        pthread_join(g.thread, NULL);
    }

    if (ret == 0 && (pending.done != 1 || rx.size != sizeof(got))) {
        ret = 9;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A no-reconnect send on a dropped connection fails, with no reconnect
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_flagged_send_reconnects_nothing(void)
{
    struct session s;
    struct dsi_call call;
    unsigned int attempts = point_count(AFPC_POINT_RECONNECT_ATTEMPT);
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    s.server->connect_state = SERVER_STATE_DISCONNECTED;

    if (ring_ask_flags(s.server, &call, afpGetVolParms, DSI_REPLY_WAIT, NULL,
                       NULL, DSI_SEND_NO_RECONNECT) != AFP_NEVER_LEFT) {
        ret = 2;
    } else if (point_count(AFPC_POINT_RECONNECT_ATTEMPT) != attempts) {
        ret = 3;
    } else if (call.refusal != DSI_REFUSED_NONE) {
        ret = 4;
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief A send's own failed reconnect writes its reason; the ending mark, none
 *
 * @param[in] how  0 for a reconnect that fails, 1 for a wiped password, 2 for
 *                 the ending mark
 * @returns 0, or the number of the step that failed
 */
static int utest_own_reconnect_writes_the_reason(int how)
{
    struct session s;
    struct dsi_call call;
    unsigned char found;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    s.server->connect_state = SERVER_STATE_DISCONNECTED;

    if (how == 1) {
        __atomic_store_n(&s.server->password_login, 1, __ATOMIC_RELEASE);
    } else if (how == 2) {
        (void) afpc_dsi_take_ending(s.server, DSI_ENDING_UNMOUNT, &found);
    }

    if (ring_ask(s.server, &call, afpGetVolParms, DSI_REPLY_WAIT, NULL, NULL)
            != AFP_NEVER_LEFT) {
        ret = 2;
    } else if (call.refusal != (how == 2 ? DSI_REFUSED_NONE
                                : DSI_REFUSED_RECONNECT_FAILED)) {
        ret = 3;
    }

    (void) afpc_dsi_clear_ending(s.server, DSI_ENDING_UNMOUNT);
    session_close(&s);
    return ret;
}

/*!
 * @brief The ending mark refuses an ask ahead and lets a no-reconnect send go
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_ask_ahead_is_refused_under_the_ending_mark(void)
{
    struct session s;
    struct dsi_call ahead;
    struct dsi_call own;
    struct dsi_header sent;
    unsigned char found;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    (void) afpc_dsi_take_ending(s.server, DSI_ENDING_SUSPEND, &found);

    if (ring_ask_flags(s.server, &ahead, afpReadExt, DSI_REPLY_WAIT, NULL,
                       NULL, DSI_SEND_ASK_AHEAD | DSI_SEND_NO_RECONNECT)
            != AFP_NEVER_LEFT) {
        ret = 2;
    } else if (ring_ask_flags(s.server, &own, afpGetVolParms, DSI_REPLY_WAIT,
                              NULL, NULL, DSI_SEND_NO_RECONNECT) != 0) {
        ret = 3;
    } else if (take_request(s.peer, &sent) != 0
               || send_header(s.peer, DSI_REPLY, DSI_DSICommand,
                              ntohs(sent.requestid), 0) != 0
               || receive_all(s.server) != 0
               || afpc_dsi_call_wait(s.server, &own) != 0) {
        ret = 4;
    }

    (void) afpc_dsi_clear_ending(s.server, DSI_ENDING_SUSPEND);
    session_close(&s);
    return ret;
}

/*!
 * @brief A request held at the wire lock as the loop ends fails unsent
 *
 * The loop's end leaves an unlisted server's connection; its ended mark alone
 * refuses the request, which had passed the send's first test before the end.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_loop_end_refuses_a_held_request(void)
{
    struct session s;
    struct sender sender;
    pthread_t thread;
    char byte;
    int ret = 0;

    if (session_open(&s, 4096) != 0) {
        return 1;
    }

    /* Another sender's frame is being written. */
    pthread_mutex_lock(&s.server->send_mutex);

    if (start_sender(&sender, &thread, s.server, DSI_REPLY_WAIT) != 0) {
        pthread_mutex_unlock(&s.server->send_mutex);
        session_close(&s);
        return 2;
    }

    ring_await_reserved(s.server, 1);

    if (raise(SIGTERM) != 0) {
        ret = 3;
    }

    while (ret == 0 && !loop_has_ended()) {
        sleep_ms(1);
    }

    pthread_mutex_unlock(&s.server->send_mutex);

    while (__atomic_load_n(&sender.sent, __ATOMIC_ACQUIRE) == 1) {
        sleep_ms(1);
    }

    if (ret == 0 && sender.sent != AFP_NEVER_LEFT) {
        ret = 4;
    } else if (ret == 0 && recv(s.peer, &byte, 1, MSG_DONTWAIT) != -1) {
        ret = 5;
    }

    /* The end frees a request that left. */
    if (sender.sent == 0) {
        loop_disconnect(s.server);
    }

    pthread_join(thread, NULL);

    /* With no loop to read the server's close, a half-close waits for none.
     * The loop's exit marks it stopped after its ended mark. */
    if (ret == 0) {
        while (loop_runs_elsewhere()) {
            sleep_ms(1);
        }

        /* Its thread is past its stopped mark: the join returns at once. */
        if (loop_started) {
            pthread_join(loop_thread, NULL);
        }

        afpc_dsi_half_close(s.server);
    }

    session_close(&s);
    return ret;
}

/*!
 * @brief Run the DSI receive path checks as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    afpc_set_test_point(test_points);
    /* A write to a peer the test has closed must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    TEST_int(utest_loop_start_wakes_every_waiter(), 0,
             "the loop's start wakes every thread waiting for it");
    TEST_int(utest_wake_up_keeps_its_handler(), 0,
             "the loop's wake-up keeps its handler through a delivery");
    TEST_int(utest_tickle_with_pending_id_is_a_request(), 0,
             "a tickle carrying a pending request's id is not its reply");
    TEST_int(utest_a_reply_and_its_payload_take_one_pass(), 0,
             "a reply's header and payload, waiting together, take one pass");
    TEST_int(utest_a_read_reply_takes_one_pass(), 0,
             "a read reply's header and payload, waiting together, take one "
             "pass");
    TEST_int(utest_an_attention_takes_one_pass(), 0,
             "an attention's header and flags, waiting together, take one "
             "pass");
    TEST_int(utest_a_tickle_takes_one_pass(), 0,
             "a tickle takes one pass");
    TEST_int(utest_a_dropped_frames_payload_goes_on_the_next_pass(), 0,
             "a dropped frame's header pass takes no payload byte, and the "
             "next pass discards the payload");
    TEST_int(utest_a_payload_not_there_yet_ends_the_pass(), 0,
             "a header whose payload is not there yet ends its pass with no "
             "wait, and the payload completes the reply");
    TEST_int(utest_request_flag_command_is_dropped(), 0,
             "a command frame with request flags is read and dropped, with "
             "no warning");
    TEST_int(utest_undefined_command_ends_session(), 0,
             "a frame with an undefined command ends the session");
    TEST_int(utest_undefined_flags_end_session(), 0,
             "a frame with undefined flags ends the session");
    TEST_int(utest_short_read_reply_ends_session(), 0,
             "a read reply shorter than its buffer's data ends the session");
    TEST_int(utest_long_read_reply_ends_session(), 0,
             "a read reply longer than its buffer ends the session");
    TEST_int(utest_read_without_buffer_fails(), 0,
             "a read reply with no buffer fails");
    TEST_int(utest_orphan_oversize_reply_is_dropped(), 0,
             "an orphan reply larger than the buffer is drained, with no "
             "warning");
    TEST_int(utest_abandoned_read_rest_is_dropped(), 0,
             "the rest of a given-up read's reply is drained");
    TEST_int(utest_read_with_no_memory_fails_and_keeps_the_stream(), 0,
             "a read whose take hook finds no memory fails, the stream kept");
    TEST_int(utest_take_hook_runs_at_the_first_pass_alone(), 0,
             "a read's take hook runs at its reply's first pass alone");
    TEST_int(utest_oversize_reply_fails_its_request(), 0,
             "a reply larger than the buffer fails its request with EIO");
    TEST_int(utest_frame_over_the_quantum_ends_session(), 0,
             "a frame over the buffer and the quantum ends the session");
    TEST_int(utest_receive_without_descriptor_reads_nothing(), 0,
             "a receive with no descriptor reads nothing");
    TEST_int(utest_drop_across_a_reconnect_keeps_the_next_stream(), 0,
             "a drop across a reconnect leaves the next connection's stream");
    TEST_int(utest_server_valid_until_removed(), 0,
             "a server is valid from its set-up until its removal");
    TEST_int(utest_disconnect_ends_a_disconnected_server(), 0,
             "a disconnect ends a server already marked disconnected");
    TEST_int(utest_disconnect_fails_a_request_without_descriptor(), 0,
             "a disconnect fails a request when the descriptor is gone");
    TEST_int(utest_disconnect_without_descriptor_ends(), 0,
             "a disconnect with no descriptor leaves the server disconnected");
    TEST_int(utest_connect_waits_for_the_frame_in_flight(), 0,
             "a connect closes the old descriptor after the frame in flight");
    TEST_int(utest_disconnect_waits_for_the_frame_in_flight(), 0,
             "a disconnect closes the descriptor after the frame in flight");
    TEST_int(utest_disconnect_shuts_the_write_side(), 0,
             "a disconnect shuts the write side after the peer's close");
    TEST_int(utest_disconnect_keeps_errno(), 0,
             "a disconnect keeps errno");
    TEST_int(utest_next_connection_outlives_the_disconnect(), 0,
             "the next connection outlives an overtaken disconnect");
    TEST_int(utest_removal_fails_a_waiting_request(), 0,
             "a removal fails a waiting request with EIO and wakes it");
    TEST_int(utest_logout_without_a_wait_takes_a_slot(), 0,
             "a logout sent without a wait takes a slot its reply frees");
    TEST_int(utest_write_to_closed_connection_fails(), 0,
             "a write to a closed connection fails and leaves it to the loop");
    TEST_int(utest_second_reply_is_dropped(), 0,
             "a second reply to an answered request is dropped");
    TEST_int(utest_reply_answers_its_connection(), 0,
             "a reply answers the request of its own connection");
    TEST_int(utest_reply_of_another_command_is_dropped(), 0,
             "a reply of another DSI command answers no request");
    TEST_int(utest_cut_off_status_read_fails_the_connect(), 0,
             "a connect whose status read is cut off returns -EIO");
    TEST_int(utest_connect_of_a_removed_server_is_refused(), 0,
             "a connect of a removed server is refused and lists nothing");
    TEST_int(utest_no_wait_request_never_reconnects(), 0,
             "a request without a wait never reconnects a disconnected server");
    TEST_int(utest_disconnect_keeps_an_answered_result(), 0,
             "a disconnect keeps an answered request's result");
    TEST_int(utest_disconnect_leaves_the_next_connection_waiting(), 0,
             "a disconnect of a replaced connection spares the next one's");
    TEST_int(utest_busy_open_keeps_the_quantum(), 0,
             "a busy refusal of a session's open leaves the quantum");
    TEST_int(utest_answer_as_the_wait_expires_is_the_result(), 0,
             "an answer in its socket as its wait runs out is the result");
    TEST_int(utest_failed_request_waits_for_its_receiver(), 0,
             "a failed request stays its sender's until the receiver is done");
    TEST_int(utest_slow_handler_is_the_result(), 0,
             "a reply whose handler runs long is the send's result");
    TEST_int(utest_unanswered_request_fails(), 0,
             "a request with no answer ends its connection at its wait");
    TEST_int(utest_unlimited_wait_is_answered(), 0,
             "a request with no limit at the ring's head takes a late reply");
    TEST_int(utest_ending_mark_limits_a_head_with_no_limit(), 0,
             "a server marked ending gives a head with no limit "
             "DSI_REPLY_WAIT, from a clock the mark restarts");
    TEST_int(utest_the_exits_store_restarts_the_clock(), 0,
             "the exit's store over a suspend's mark restarts the reply "
             "clock");
    TEST_int(utest_ending_mark_holds_a_short_wait(), 0,
             "a server marked ending holds its head past the head's own "
             "wait, which expires once the mark is cleared");
    TEST_int(utest_unsent_request_takes_no_answer(), 0,
             "a request held at the wire lock takes no ID, and no answer");
    TEST_int(utest_tickle_waits_for_no_writer(), 0,
             "a tickle skips a frame on its way instead of waiting");
    TEST_int(utest_restart_keeps_its_reconnect(), 0,
             "a restart keeps its reconnect from the password's write to its "
             "wipe");
    TEST_int(utest_a_restart_leaves_a_live_session(0), 0,
             "a restart of a session left connected answers 0 and keeps its "
             "connection and its address");
    TEST_int(utest_a_restart_leaves_a_live_session(1), 0,
             "a restart under a disconnect's ending mark answers -1 with "
             "ECONNABORTED");
    TEST_int(utest_tickle_waits_for_no_room(), 0,
             "a tickle skips a full socket instead of waiting");
    TEST_int(utest_tickle_leads_no_opening_connection(), 0,
             "a tickle never leads a connection whose session has not "
             "opened");
    TEST_int(utest_request_of_a_replaced_connection_fails_unsent(), 0,
             "a request held at the wire lock as a reconnect replaced its "
             "connection fails unsent");
    TEST_int(utest_interrupted_write_goes_on(), 0,
             "a write a signal cuts short goes on where it stopped, held "
             "until the frame's last piece where ending the hold sends "
             "nothing");
    TEST_int(utest_cut_frame_ends_the_connection(), 0,
             "a frame the write cuts short restarts the clock at the short "
             "return, goes on held, then ends its hold and its connection");
    TEST_int(utest_long_frame_holds_to_its_end(), 0,
             "a frame past 64 KiB leaves in one send, or two where ending the "
             "hold sends nothing, holding its partial segments to its end, "
             "in sends of a MiB past the head at most, and in one unheld send "
             "where its connection does not hold");
    TEST_int(utest_short_frame_holds_nothing(), 0,
             "a frame of one piece holds nothing");
    TEST_int(utest_hold_follows_send_buffer_room(), 0,
             "a small send buffer stops the hold only under TCP_NOPUSH");
    TEST_int(utest_connect_stores_its_hold(), 0,
             "a connect stores whether its frames hold");
    TEST_int(utest_failed_send_ends_where_part_may_be_queued(), 0,
             "a failed send ends its connection wherever part of the frame "
             "may be queued");
    TEST_int(utest_request_takes_its_connections_id(), 0,
             "a request carries an ID of its own connection's sequence");
    TEST_int(utest_write_takes_its_slots_wait(), 0,
             "a write takes its slot's wait, whatever its size");
    TEST_int(utest_disk_commands_lead_with_no_limit(), 0,
             "a copy, a move, a fork's flush and its sync lead with no "
             "limit, a fork's close with DSI_REPLY_WAIT");
    TEST_int(utest_mapid_reads_the_name(), 0,
             "an FPMapID reply's name is read where the reply puts it");
    TEST_int(utest_mapping_finds_common_ids(), 0,
             "a server knowing the user's ID and name makes the IDs common");
    TEST_int(utest_reply_remainder_is_awaited_whole(), 0,
             "a reply read in part is awaited whole");
    TEST_int(utest_pass_without_bytes_returns(), 0,
             "a receive pass that finds no bytes returns");
    TEST_int(utest_pass_below_the_mark_takes_what_waits(), 0,
             "a receive pass takes the bytes that wait below the mark");
    TEST_int(utest_pass_below_the_mark_with_nagle_on(), 0,
             "a receive pass takes them from a server with Nagle on");
    TEST_int(utest_mark_stays_within_half_the_buffer(), 0,
             "the socket holds back no more than half its receive buffer");
    TEST_int(utest_long_payload_is_awaited_a_batch_at_a_time(), 0,
             "a long payload is awaited a batch at a time");
    TEST_int(utest_pass_of_two_batches_holds_nothing_back(), 0,
             "a pass that took two batches holds nothing back");
    TEST_int(utest_user_info_reads_the_ids(), 0,
             "an FPGetUserInfo reply's IDs are read as its bitmap packs them");
    TEST_int(utest_send_waits_for_a_place(), 0,
             "a send waits for a place in a full ring and goes at a reply");
    TEST_int(utest_ring_length_follows_the_replay_cache(), 0,
             "the ring's length is the replay cache the session's open names");
    TEST_int(utest_given_up_slot_stays_until_its_reply(), 0,
             "a given-up request keeps its slot until its late reply");
    TEST_int(utest_give_up_waits_for_the_pass_filling_it(), 0,
             "a give-up waits for the pass filling its call, and the call "
             "ends with the reply's result");
    TEST_int(utest_end_fails_every_waiting_call(), 0,
             "the end of a connection fails every waiting call with EIO");
    TEST_int(utest_reply_cut_short_as_its_connection_ends_fails(), 0,
             "a reply cut short as its connection ends fails its request "
             "with EIO");
    TEST_int(utest_connecting_head_is_given_up(), 0,
             "a connecting connection's silent head is given up, then the "
             "connection ends");
    TEST_int(utest_half_close_waits_for_the_end(), 0,
             "a half-close waits for the end of the connection it shut");
    TEST_int(utest_reply_of_no_slot_is_dropped_at_info(), 0,
             "a reply that answers no request is dropped with a line at INFO");
    TEST_int(utest_any_reply_restarts_the_clock(), 0,
             "any reply restarts the connection's clock, a tickle does not");
    TEST_int(utest_long_frame_restarts_the_clock_at_the_head(), 0,
             "a frame past 64 KiB restarts the clock only at the ring's head, "
             "at its sends' returns");
    TEST_int(utest_generation_step_takes_both_locks(), 0,
             "a connection generation's step takes the wire lock and the "
             "state lock");
    TEST_int(utest_longest_move_leaves_whole(), 0,
             "a move of three of the longest names leaves in one frame");
    TEST_int(utest_held_place_fills_the_ring(), 0,
             "a sender that holds a place and no turn fills a ring of one "
             "place");
    TEST_int(utest_place_wait_ends_with_its_connection(), 0,
             "a wait for a place ends at its connection's end");
    TEST_int(utest_refused_frame_gives_its_place_back(), 0,
             "a frame refused at the wire lock gives its place back");
    TEST_int(utest_request_of_an_ended_connection_fails_unsent(), 0,
             "a request held at the wire lock as its connection ends fails "
             "unsent");
    TEST_int(utest_idle_ring_request_restarts_the_clock(), 0,
             "a request into an idle ring restarts the clock as it takes its "
             "slot");
    TEST_int(utest_frame_holds_the_wire_lock_to_its_end(), 0,
             "a frame holds the wire lock while its send waits, and leaves "
             "whole");
    TEST_int(utest_attention_message_is_read_off_the_loop(), 0,
             "an attention's message is read off the loop's thread");
    TEST_int(utest_give_up_waits_through_the_end(), 0,
             "a give-up waits for the pass filling its call through the end "
             "of the connection");
    TEST_int(utest_fork_tie_stays_on_its_thread(), 0,
             "a fork's tie stays on the thread that set it");
    TEST_int(utest_reply_ended_between_passes_is_dropped(), 0,
             "the rest of a reply whose request ended between two of its "
             "passes is dropped quietly");
    TEST_int(utest_give_up_goes_on_after_a_pass(), 0,
             "a give-up that meets a pass which is not its reply's last goes "
             "on at that pass's exit");
    TEST_int(utest_wait_goes_on_through_an_older_end(), 0,
             "a wait goes on through the end of an older connection");
    TEST_int(utest_read_waiter_wakes_once_at_done(), 0,
             "the waiter of a read of several passes is woken once, at done, "
             "and the status counts its return");
    TEST_int(utest_give_up_during_a_reads_last_pass_returns(), 0,
             "a give-up during a read's last pass returns");
    TEST_int(utest_flagged_send_reconnects_nothing(), 0,
             "a send with the no-reconnect flag on a dropped connection "
             "reconnects nothing");
    TEST_int(utest_own_reconnect_writes_the_reason(0), 0,
             "a send's own reconnect that fails writes its reason");
    TEST_int(utest_own_reconnect_writes_the_reason(1), 0,
             "a send's own reconnect refused for a wiped password writes its "
             "reason");
    TEST_int(utest_own_reconnect_writes_the_reason(2), 0,
             "a send refused under the ending mark writes no reason");
    TEST_int(utest_ask_ahead_is_refused_under_the_ending_mark(), 0,
             "an ask ahead is refused under the ending mark, and a reader's "
             "own send goes");
    /* This case ends the loop; it runs last. */
    TEST_int(utest_loop_end_refuses_a_held_request(), 0,
             "a request held at the wire lock as the loop ends fails unsent");
    return test_tap_finish();
}
