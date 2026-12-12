/*
 *  dsi.c
 *
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2025-2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief DSI framing, the request queue and reply dispatch of a session
 *
 * The DSI layer, the bottom of libafpclient, with the event loop beside it.
 * Lane: DSI, under every other lane.
 * Northbound: the protocol layer.
 * Southbound: the server's TCP connection.
 */

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "afp_replies.h"
#include "client.h"
#include "codepage.h"
#include "dsi.h"
#include "dsi_protocol.h"
#include "uam_registry.h"
#include "utils.h"

/* Define DEBUG_DSI explicitly to get reams of DSI debugging information. */

/*! @brief A frame's bytes: the head, then data from the caller's buffer */
struct dsi_frame {
    char *head;        /*!< the DSI header and the command's parameters */
    size_t head_len;   /*!< bytes of head */
    const char *data;  /*!< the data, or NULL */
    size_t data_len;   /*!< bytes of data */
};

static int afpc_dsi_write_frame(struct afp_server *server,
                                const struct dsi_frame *frame,
                                unsigned char subcommand, int tied,
                                unsigned int session,
                                struct dsi_request *request);
int convert_utf8dec_to_utf8pre(const char *src, int src_len,
                               char *dest, int dest_len);
int convert_utf8pre_to_utf8dec(const char *src, int src_len,
                               char *dest, int dest_len);

struct dsi_attention_context {
    struct afp_server *server;
    unsigned int connection_generation;
    char packet[];
};

/*!
 * @brief Take the session's next request ID
 *
 * A connect restarts the IDs of a server without a replay cache under the
 * same lock, so the generation read with the ID is that of the ID's
 * sequence.
 *
 * @param[in,out] server      the server, whose last request ID advances
 * @param[out]    generation  receives the generation of the connection the
 *                            ID is for, or NULL
 * @returns the ID, in network byte order
 */
static uint16_t take_request_id(struct afp_server *server,
                                unsigned int *generation)
{
    uint16_t id;
    pthread_mutex_lock(&server->requestid_mutex);

    if (server->lastrequestid == 65535) {
        /* AFP 3.3+: Don't reset to 0 if replay cache is supported.
         * Request IDs wrap around but remain persistent across reconnects. */
        if (!server->supports_replay_cache) {
            server->lastrequestid = 0;
        } else {
            server->lastrequestid = 1;  /* Wrap to 1, avoiding 0 */
        }
    } else {
        server->lastrequestid++;
    }

    server->expectedrequestid = server->lastrequestid;
    id = htons(server->lastrequestid);

    if (generation) {
        *generation = afp_server_connection_generation(server);
    }

    pthread_mutex_unlock(&server->requestid_mutex);
    return id;
}

/*!
 * @brief Fill a DSI header, whose request ID its send takes
 *
 * The send takes the ID with the generation of the connection the frame
 * goes out on, so a connect between the two leaves no frame an ID of the
 * sequence the connect ended.
 *
 * @param[in]  server   unused
 * @param[out] header   the header
 * @param[in]  command  the DSI command
 */
void afpc_dsi_setup_header(struct afp_server * server,
                           struct dsi_header * header,
                           char command)
{
    (void) server;
    memset(header, 0, sizeof(struct dsi_header));
    header->command = command;
}

/*!
 * @brief Send a tickle unless a frame or a full socket is in its way
 *
 * The loop thread must not block, as it reads every server's replies; a
 * frame under way keeps the session alive. No tickle goes during a reconnect.
 *
 * @param[in,out] server  server to tickle
 */
static void afpc_dsi_tickle_unless_busy(struct afp_server *server)
{
    struct dsi_header header;
    struct pollfd pfd;

    if (pthread_mutex_trylock(&server->send_mutex) != 0) {
        return;
    }

    pfd.fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    pfd.events = POLLOUT;

    if (pfd.fd >= 0 && poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLOUT)) {
        struct dsi_frame frame = {
            .head = (char *) &header,
            .head_len = sizeof(header),
        };
        afpc_dsi_setup_header(server, &header, DSI_DSITickle);
        header.requestid = take_request_id(server, NULL);
        (void) afpc_dsi_write_frame(server, &frame, DSI_DSITickle, 0, 0,
                                    NULL);
    }

    pthread_mutex_unlock(&server->send_mutex);
}

/*!
 * @brief Tell an idle server the session is alive
 *
 * @param[in,out] server  server to tickle
 * @returns 0
 */
int afpc_dsi_sendtickle(struct afp_server *server)
{
    afpc_dsi_tickle_unless_busy(server);
    return 0;
}

/*!
 * @brief Open a DSI session, offering the client's attention quantum
 *
 * @param[in,out] server  the server
 * @returns afpc_dsi_send()'s result
 */
int afpc_dsi_opensession(struct afp_server *server)
{
    struct {
        struct dsi_header dsi_header  __attribute__((__packed__));
        uint8_t flags;
        uint8_t length;
        uint32_t rx_quantum;
    } __attribute__((__packed__)) dsi_opensession_header;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSIOpenSession);
    memcpy(&dsi_opensession_header.dsi_header, &hdr, sizeof(struct dsi_header));
    /* Advertize our rx quantum */
    dsi_opensession_header.flags = 1;
    dsi_opensession_header.length = sizeof(unsigned int);
    dsi_opensession_header.rx_quantum = htonl(server->attention_quantum);
    return afpc_dsi_send(server, (char *) &dsi_opensession_header,
                         sizeof(dsi_opensession_header), DSI_LOGIN_TIMEOUT,
                         DSI_DSIOpenSession, NULL);
}

/*!
 * @brief Whether one time is later than another
 *
 * @param[in] a  a time
 * @param[in] b  another
 * @returns 1 when a is later than b, 0 otherwise
 */
static int later(const struct timespec *a, const struct timespec *b)
{
    return a->tv_sec > b->tv_sec
           || (a->tv_sec == b->tv_sec && a->tv_nsec > b->tv_nsec);
}

/*!
 * @brief Whether a request of the connection awaits its reply with a limit
 *
 * A request has a deadline once its frame is written or finds no room.
 *
 * @param[in] request     a queued request
 * @param[in] generation  the connection's generation
 * @returns 1 when it is, 0 otherwise
 */
static int awaited(const struct dsi_request *request, unsigned int generation)
{
    return !request->done_waiting && request->deadline.tv_sec != 0
           && request->connection_generation == generation;
}

/*!
 * @brief End a queued request's wait with a result, unless it has one
 *
 * Caller holds request_queue_mutex.
 *
 * @param[in,out] request  the request
 * @param[in]     result   the result its sender's wait returns
 * @returns 1 for a request the call ended, 0 for one that had a result
 */
static int end_request(struct dsi_request *request, int result)
{
    int ended = 0;
    pthread_mutex_lock(&request->waiting_mutex);

    if (!request->done_waiting) {
        request->return_code = result;
        request->done_waiting = 1;
        ended = 1;
    }

    pthread_mutex_unlock(&request->waiting_mutex);

    if (ended && request->notice.ended) {
        request->notice.ended(request->notice.context);
    }

    /* The sender wakes last: it finds nothing left to wait for. */
    if (ended) {
        pthread_cond_signal(&request->waiting_cond);
    }

    return ended;
}

/*!
 * @brief Drop a queued request still unanswered under an ID just taken again
 *
 * A reply under the ID is then the new request's, but for the rest of one
 * partly taken (afpc_dsi_find_request()). Caller holds request_queue_mutex.
 *
 * @param[in,out] server      server whose queue to search
 * @param[in]     id          the request ID, in host byte order
 * @param[in]     generation  the connection's generation
 * @returns the dropped request's command, or -1 where none was dropped
 */
static int drop_request_under(struct afp_server *server, unsigned short id,
                              unsigned int generation)
{
    int dropped = -1;

    for (struct dsi_request *p = server->command_requests; p; p = p->next) {
        if (p->requestid != id || p->connection_generation != generation) {
            continue;
        }

        if (end_request(p, ETIMEDOUT)) {
            dropped = p->subcommand;
        }
    }

    return dropped;
}

/*!
 * @brief Give a connection's awaited requests one wait from this moment
 *
 * A request queued past its deadline takes it too: a server that answers in
 * order sends its reply next. Caller holds request_queue_mutex.
 *
 * @param[in,out] server      server whose awaited requests take the deadline
 * @param[in]     generation  the generation of the reply's connection
 */
static void restart_waits(struct afp_server *server, unsigned int generation)
{
    struct timespec deadline;
    int wait = 0;

    for (const struct dsi_request *p = server->command_requests; p;
            p = p->next) {
        if (awaited(p, generation) && p->wait > wait) {
            wait = p->wait;
        }
    }

    if (wait == 0) {
        return;
    }

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += max(wait, server->reply_wait);

    for (struct dsi_request *p = server->command_requests; p; p = p->next) {
        if (!awaited(p, generation)) {
            continue;
        }

        pthread_mutex_lock(&p->waiting_mutex);

        /* A waiter finds a later deadline when its wait ends, in
         * afpc_dsi_wait(); a sooner one it must hear of. */
        if (later(&p->deadline, &deadline)) {
            pthread_cond_signal(&p->waiting_cond);
        }

        p->deadline = deadline;
        pthread_mutex_unlock(&p->waiting_mutex);
    }
}

/*!
 * @brief Read the clock a call's start and a deadline's end are kept by
 *
 * @returns the time in nanoseconds
 */
static int64_t mark_clock(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t) now.tv_sec * 1000000000 + now.tv_nsec;
}

/*!
 * @brief Keep the moment a request's deadline passed unanswered
 *
 * A deadline a reply renewed counts as now. Caller holds no queue lock.
 *
 * @param[in,out] server   the server
 * @param[in]     request  the caller's request, given up at its deadline
 */
static void note_ran_out(struct afp_server *server,
                         const struct dsi_request *request)
{
    struct timespec now;
    int64_t late;
    int64_t at;
    pthread_mutex_lock(&server->request_queue_mutex);
    clock_gettime(CLOCK_REALTIME, &now);
    late = (int64_t)(now.tv_sec - request->deadline.tv_sec) * 1000000000
           + (now.tv_nsec - request->deadline.tv_nsec);
    at = mark_clock() - max(late, 0);

    if (at > __atomic_load_n(&server->ran_out, __ATOMIC_RELAXED)) {
        __atomic_store_n(&server->ran_out, at, __ATOMIC_RELEASE);
    }

    pthread_mutex_unlock(&server->request_queue_mutex);
}

/*!
 * @brief Take a sender's request off the queue, once no receiver holds it
 *
 * The request lives in its sender's storage; a flush may have taken it off
 * already. Every answer and failure is given under the queue's lock to a
 * queued request, so once the call returns no thread writes the request,
 * and the sender reads its result without a lock.
 *
 * @param[in,out] server    server whose queue held the request
 * @param[in,out] toremove  the sender's request
 */
static void afpc_dsi_remove_from_request_queue(struct afp_server *server,
                                               struct dsi_request *toremove)
{
#ifdef DEBUG_DSI
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "*** Removing %d, %s", toremove->requestid,
                   afp_get_command_name(toremove->subcommand));
#endif
    pthread_mutex_lock(&server->request_queue_mutex);

    /* The receiver may still be filling the request's buffer. */
    while (toremove->receiving) {
        pthread_cond_wait(&server->request_queue_cond,
                          &server->request_queue_mutex);
    }

    for (struct dsi_request **link = &server->command_requests; *link;
            link = &(*link)->next) {
        if (*link == toremove) {
            *link = toremove->next;
            server->stats.requests_pending--;
            break;
        }
    }

    pthread_mutex_unlock(&server->request_queue_mutex);
    pthread_cond_destroy(&toremove->waiting_cond);
    pthread_mutex_destroy(&toremove->waiting_mutex);
}

/*!
 * @brief Empty a server's queue before it reconnects
 *
 * A reply the old connection still delivers then matches no request. A request
 * already answered keeps its result; each other one wakes with -EIO, and its
 * sender's call returns with it.
 *
 * @param[in,out] server  server whose queue to empty
 */
void afpc_dsi_flush_request_queue(struct afp_server *server)
{
    struct dsi_request *p, *next;
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "Flushing pending request queue before reconnection");
    pthread_mutex_lock(&server->request_queue_mutex);
    p = server->command_requests;
    server->command_requests = NULL;

    while (p) {
        next = p->next;
        p->next = NULL;
        server->stats.requests_pending--;
        end_request(p, -EIO);
        p = next;
    }

    pthread_mutex_unlock(&server->request_queue_mutex);
}

/*!
 * @brief Wake every request waiting on a server with an error
 *
 * A request already answered, or of a newer connection, is left as it is;
 * each stays queued for its sender to remove.
 *
 * @param[in,out] server      server whose requests fail
 * @param[in]     error       the result they receive
 * @param[in]     generation  generation of the connection that ended
 */
void afpc_dsi_fail_request_queue(struct afp_server *server, int error,
                                 unsigned int generation)
{
    pthread_mutex_lock(&server->request_queue_mutex);

    for (struct dsi_request *p = server->command_requests; p; p = p->next) {
        if ((int)(p->connection_generation - generation) > 0) {
            continue;
        }

        end_request(p, error);
    }

    pthread_mutex_unlock(&server->request_queue_mutex);
}


/*!
 * @brief Send a request, whose reply its command's own parser reads
 *
 * @param[in]     server      server to send to
 * @param[in,out] msg         request frame, DSI header first
 * @param[in]     size        bytes of msg
 * @param[in]     wait        the request's own wait in seconds, as
 *                            afpc_dsi_send_with_reply() takes it
 * @param[in]     subcommand  AFP command, or the DSI command of DSI's own
 *                            exchanges
 * @param[in,out] other       destination of the reply's contents
 * @returns afpc_dsi_send_with_reply()'s result
 */
int afpc_dsi_send(struct afp_server *server, char *msg, int size, int wait,
                  unsigned char subcommand, void *other)
{
    return afpc_dsi_send_with_reply(server, msg, size, wait, subcommand,
                                    other, NULL, NULL);
}

/*!
 * @brief Whether a request went without the server's answer
 *
 * AFP's answers are kFPNoErr and -5000 down; anything else leaves open
 * whether the server acted.
 *
 * @param[in] rc  the request's result
 * @returns 1 for a result that is no answer, 0 for an answer
 */
int afpc_dsi_unanswered(int rc)
{
    return rc != kFPNoErr && rc > kFPAccessDenied;
}

/*!
 * @brief Compute the wait for a reply whose data moves at bytes_per_second
 *
 * @param[in] server            server with the default reply timeout
 * @param[in] bytes             bytes the command or its reply carries
 * @param[in] bytes_per_second  slowest rate to wait for, above 0
 * @returns the default timeout plus a second per bytes_per_second bytes, the
 *          addition capped at DSI_MAX_TRANSFER_WAIT
 */
int afpc_dsi_transfer_wait(const struct afp_server *server, uint64_t bytes,
                           unsigned int bytes_per_second)
{
    return server->dsi_default_timeout
           + (int) min(bytes / bytes_per_second, DSI_MAX_TRANSFER_WAIT);
}

/*!
 * @brief Set the deadline of a request that was written or found no room
 *
 * A frame that waited for room shares a deadline that was running when the
 * wait began. Caller holds send_mutex.
 *
 * @param[in]     server   server whose request queue to read
 * @param[in,out] request  the request, with a wait above 0
 * @param[in]     waited   milliseconds its frame waited for room, 0 for one
 *                         written
 */
static void afpc_dsi_set_deadline(struct afp_server *server,
                                  struct dsi_request *request, int64_t waited)
{
    const struct dsi_request *other = NULL;
    struct timespec now;
    struct timespec began;
    int64_t ns;
    pthread_mutex_lock(&server->request_queue_mutex);
    clock_gettime(CLOCK_REALTIME, &now);
    ns = (int64_t) now.tv_sec * 1000000000 + now.tv_nsec - waited * 1000000;
    began.tv_sec = (time_t)(ns / 1000000000);
    began.tv_nsec = (long)(ns % 1000000000);

    /* Under send_mutex, only a request written ahead of this one counts. */
    for (const struct dsi_request *p = server->command_requests;
            p && other == NULL; p = p->next) {
        if (awaited(p, request->connection_generation)
                && later(&p->deadline, &began)) {
            other = p;
        }
    }

    if (other != NULL) {
        request->deadline = other->deadline;
    } else if (waited > 0
               && __atomic_load_n(&server->ran_out, __ATOMIC_RELAXED)
               > mark_clock() - waited * 1000000) {
        /* A deadline ran out in the wait, its request gone: the frame's is
         * the wait's start, which leaves ran_out at that deadline's moment. */
        request->deadline = began;
    } else {
        request->deadline = now;
        request->deadline.tv_sec += max(request->wait, server->reply_wait);
    }

    pthread_mutex_unlock(&server->request_queue_mutex);
}

static _Thread_local const struct afp_server *tied_server;
static _Thread_local unsigned int tied_session;
static _Thread_local int fork_unsent;
static _Thread_local int no_reconnect;
/* The start of the thread's marked call, 0 outside one, and its nesting */
static _Thread_local int64_t call_mark;
static _Thread_local unsigned int call_marks;

/*!
 * @brief Have the calling thread's requests start no reconnect from now on
 *
 * Its requests fail with EIO when disconnected, and send no kept close.
 */
void afpc_dsi_start_no_reconnect(void)
{
    no_reconnect = 1;
}

/*!
 * @brief Tie the calling thread's next request to the session of a fork
 *
 * A new session reuses fork numbers, so the request fails with EIO once a
 * reconnect has started one. The tie lasts until the thread's next send.
 *
 * @param[in] server   the fork's server
 * @param[in] session  the session generation that gave the fork
 * @param[in] forkid   the fork's number
 * @returns forkid
 */
unsigned short afpc_dsi_fork(const struct afp_server *server,
                             unsigned int session, unsigned short forkid)
{
    tied_server = server;
    tied_session = session;
    return forkid;
}

/*!
 * @brief Whether the thread's last request tied to a fork went unwritten
 *
 * The server then holds the fork as it was.
 *
 * @returns 1 when the frame was not written, 0 otherwise
 */
int afpc_dsi_fork_unsent(void)
{
    return fork_unsent;
}

/*!
 * @brief Whether the thread may write a frame to the descriptor it loaded
 *
 * The reconnect flag is set before a new descriptor is published and cleared
 * after any new session is counted: a writer on it sees the flag or the count.
 *
 * @param[in] server   the server
 * @param[in] tied     1 for a frame tied to a fork
 * @param[in] session  that fork's session generation
 * @returns 1 when the frame may be written, 0 when it fails with EIO
 */
static int may_write(const struct afp_server *server, int tied,
                     unsigned int session)
{
    if (afp_server_reconnects_here(server)) {
        return 1;
    }

    return !afp_server_reconnect_is_in_progress(server)
           && (!tied || session == afp_server_session_generation(server));
}

/*!
 * @brief Shut both directions of a connection
 *
 * Each direction is shut on a call of its own: macOS refuses SHUT_RDWR once
 * the peer's close has arrived and leaves the write side open.
 *
 * @param[in] fd  the connection's descriptor
 */
static void shut_both_ways(int fd)
{
    shutdown(fd, SHUT_WR);
    shutdown(fd, SHUT_RD);
}

/*!
 * @brief Whether a failed send of a frame must end its connection
 *
 * Once part of a frame is queued, the next frame would start inside it. A
 * send that counted bytes queued them, and a BSD kernel fails a send that
 * queued part of its data, so a failure that counted none may have queued
 * some, unless the send would have blocked. A connection the peer reset,
 * or whose sending side or descriptor is gone, takes no next frame.
 *
 * @param[in] counted  the frame's bytes the sends counted
 * @param[in] err      the failed send's errno, not EINTR
 * @returns 1 when the connection must end, 0 otherwise
 */
int afpc_dsi_failed_send_ends_connection(size_t counted, int err)
{
    if (err == EPIPE || err == ECONNRESET || err == EBADF) {
        return 0;
    }

    return counted > 0 || !(err == EAGAIN || err == EWOULDBLOCK);
}

/*!
 * @brief The realtime clock in milliseconds, the clock of the deadlines
 *
 * @returns the milliseconds since the epoch
 */
static int64_t realtime_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int64_t) now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/*!
 * @brief Whether a frame's write goes on after a wait for room brought none
 *
 * Caller holds send_mutex.
 *
 * @param[in,out] server   the server
 * @param[in]     fd       the connection's descriptor
 * @param[in,out] request  the frame's request, or NULL for a frame without one
 * @param[in,out] since    the millisecond the socket last had room, 0 before
 *                         the first look that brought none
 * @param[in]     started  the millisecond the send that brought none began
 * @returns 1 for a write that waits for room again, 0 for one that ends
 */
static int write_goes_on(struct afp_server *server, int fd,
                         struct dsi_request *request, int64_t *since,
                         int64_t started)
{
    struct timeval look = { 0, 0 };
    socklen_t len = sizeof(look);
    struct timespec now;
    int64_t ms;
    int goes_on;

    /* Without a send timeout the socket did not wait: the frame ends. */
    if (getsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &look, &len) != 0
            || (look.tv_sec == 0 && look.tv_usec == 0)) {
        return 0;
    }

    clock_gettime(CLOCK_REALTIME, &now);
    ms = (int64_t) now.tv_sec * 1000 + now.tv_nsec / 1000000;

    /* A send that returns late puts no deadline of its look after it. */
    if (*since == 0) {
        *since = started;

        if (request != NULL && request->wait > 0) {
            afpc_dsi_set_deadline(server, request, ms - *since);
        }
    }

    if (request == NULL) {
        return ms - *since < (int64_t) server->dsi_default_timeout * 1000;
    }

    pthread_mutex_lock(&server->request_queue_mutex);
    goes_on = request->wait < 0 || later(&request->deadline, &now);
    pthread_mutex_unlock(&server->request_queue_mutex);
    return goes_on;
}

/*!
 * @brief Fail the requests whose frames wait behind one the server took none of
 *
 * The socket is as full for each. Caller holds send_mutex.
 *
 * @param[in,out] server   the server
 * @param[in]     request  the request whose frame failed
 */
static void fail_unwritten(struct afp_server *server,
                           const struct dsi_request *request)
{
    pthread_mutex_lock(&server->request_queue_mutex);

    for (struct dsi_request *p = server->command_requests; p; p = p->next) {
        if (p->wait > 0 && p->deadline.tv_sec == 0
                && p->connection_generation
                == request->connection_generation) {
            end_request(p, -EIO);
        }
    }

    pthread_mutex_unlock(&server->request_queue_mutex);
}

/*!
 * @brief Write one DSI frame to the server's socket
 *
 * Caller holds send_mutex: frames never interleave, the descriptor stays open.
 *
 * @param[in,out] server      server with a connected socket
 * @param[in]     frame       the frame's head, at any address, and data
 * @param[in]     subcommand  the AFP command the frame carries
 * @param[in]     tied        1 for a frame tied to a fork
 * @param[in]     session     that fork's session generation
 * @param[in,out] request     the frame's queued request, or NULL for none
 * @returns 0 once the frame is written, or -EIO
 */
static int afpc_dsi_write_frame(struct afp_server *server,
                                const struct dsi_frame *frame,
                                unsigned char subcommand, int tied,
                                unsigned int session,
                                struct dsi_request *request)
{
    /* The head may be unaligned, so its command is read as a byte. */
    unsigned char command =
        (unsigned char) frame->head[offsetof(struct dsi_header, command)];
    int fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    /* iov_base has no const, but the send only reads the data. */
    void *data = (void *) frame->data; /* NOSONAR */
    struct iovec iov[2] = {
        { .iov_base = frame->head, .iov_len = frame->head_len },
        { .iov_base = data, .iov_len = frame->data_len },
    };
    struct msghdr msg = {
        .msg_iov = iov,
        .msg_iovlen = frame->data_len > 0 ? 2 : 1,
    };
    ssize_t ret;
    size_t sent = 0;
    int64_t since = 0;
    int last = 0;

    if (!may_write(server, tied, session)) {
        return -EIO;
    }

    while (msg.msg_iovlen > 0) {
        int flags = MSG_NOSIGNAL | (last ? MSG_DONTWAIT : 0);
        int64_t started = since == 0 ? realtime_ms() : since;
        /* A part on its own goes by send(): FreeBSD's sendmsg() allocates
         * in the kernel for the iovec it copies in. */
        ret = msg.msg_iovlen == 1
              ? send(fd, msg.msg_iov->iov_base, msg.msg_iov->iov_len, flags)
              : sendmsg(fd, &msg, flags);

        if (ret < 0) {
            int err = errno;
            int none = err == EAGAIN || err == EWOULDBLOCK;

            if (err == EINTR) {
                continue;
            }

            /* The socket took nothing in its wait for room. */
            if (none && !last) {
                last = !write_goes_on(server, fd, request, &since, started);

                /* A reply from here on tells what the frame left behind. */
                if (last) {
                    afp_server_await_room(server);
                }

                continue;
            }

            if (none && since != 0) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "dsi_send: no room on fd=%d within the wait: "
                               "a frame of DSI command %u stopped at %zu of "
                               "%zu bytes", fd, command, sent,
                               frame->head_len + frame->data_len);

                if (request != NULL) {
                    note_ran_out(server, request);
                }

                /* The connection stays, and the socket is as full for the
                 * frames in line. */
                if (sent == 0 && request != NULL) {
                    fail_unwritten(server, request);
                }
            } else if (err != EPIPE && err != EBADF) {
                /* A connection the server has closed ends when the loop
                 * reads the close; the write only reports it. */
                perror("writing to server");
            }

            if (afpc_dsi_failed_send_ends_connection(sent, err)) {
                log_for_client(NULL, AFPFSD, LOG_ERR,
                               "dsi_send: ending the connection on fd=%d: a frame of DSI command %u failed with %zu of %zu bytes counted: %s (errno=%d)",
                               fd, command, sent,
                               frame->head_len + frame->data_len,
                               strerror(err), err);
                shut_both_ways(fd);
            }

            return -EIO;
        }

        sent += (size_t) ret;

        /* Room again: the deadline comes at the frame's end or a later look. */
        if (since != 0 && request != NULL) {
            pthread_mutex_lock(&server->request_queue_mutex);
            request->deadline.tv_sec = 0;
            request->deadline.tv_nsec = 0;
            pthread_mutex_unlock(&server->request_queue_mutex);
        }

        since = 0;
        last = 0;

        while (msg.msg_iovlen > 0
                && (size_t) ret >= msg.msg_iov->iov_len) {
            ret -= (ssize_t) msg.msg_iov->iov_len;
            msg.msg_iov++;
            msg.msg_iovlen--;
        }

        if (msg.msg_iovlen > 0) {
            msg.msg_iov->iov_base = (char *) msg.msg_iov->iov_base + ret;
            msg.msg_iov->iov_len -= (size_t) ret;
        }
    }

    server->stats.tx_bytes += frame->head_len + frame->data_len;

    /* DSICommand frames carry AFP requests, and DSIWrite frames carry
     * writes. Status, session, and tickle exchanges are DSI's own. */
    if (command == DSI_DSICommand || command == DSI_DSIWrite) {
        server->stats.commands[subcommand]++;
    }

    return 0;
}

/*!
 * @brief End the sends on a descriptor taken from its connection
 *
 * A sender writes its frame, under send_mutex, to the descriptor it loaded
 * at the frame's start. The shutdown fails a send waiting for room, and
 * taking the mutex waits for the frame, so the caller closes a descriptor
 * no sender writes on, and its number can be reused.
 *
 * @param[in,out] server  server the descriptor was taken from
 * @param[in]     fd      the descriptor
 */
void afpc_dsi_end_sends(struct afp_server *server, int fd)
{
    shut_both_ways(fd);
    pthread_mutex_lock(&server->send_mutex);
    pthread_mutex_unlock(&server->send_mutex);
}

/*!
 * @brief Take the calling thread's tie to a fork's session for its request
 *
 * @param[in]  server       server the request goes to
 * @param[out] tie_session  the session generation of the tied fork
 * @returns 1 when the request carries the tie, 0 otherwise
 */
static int take_tie(const struct afp_server *server,
                    unsigned int *tie_session)
{
    int tied = server != NULL && tied_server == server;
    *tie_session = tied_session;
    tied_server = NULL;

    if (tied) {
        fork_unsent = 1;
    }

    return tied;
}

/*!
 * @brief Make a session ready for a request, and set its frame's length
 *
 * A request with a wait reconnects a disconnected session that is not
 * suspended; one without a wait, or of a thread that starts none, does not.
 *
 * @param[in]     server      server to send to
 * @param[in,out] frame       the request's head, DSI header first and at any
 *                            address, and its data; the call sets its length
 * @param[in,out] wait        the request's own wait in seconds, where
 *                            DSI_DEFAULT_TIMEOUT becomes the server's default
 * @param[in]     subcommand  AFP command, or DSI's own for its exchanges
 * @param[in]     tied        1 for a request tied to a fork
 * @returns 0, -EINVAL for an unusable server or frame, or -EIO otherwise
 */
static int prepare_send(struct afp_server *server,
                        const struct dsi_frame *frame, int *wait,
                        unsigned char subcommand, int tied)
{
    struct dsi_header header;

    if (frame->data_len > UINT32_MAX - (frame->head_len - sizeof(header))) {
        return -EINVAL;
    }

    /* A packed packet lies at any address, so its header is copied out,
     * and back in once changed. */
    memcpy(&header, frame->head, sizeof(header));
    header.length = htonl((uint32_t)(frame->head_len - sizeof(header)
                                     + frame->data_len));
    memcpy(frame->head, &header, sizeof(header));

    if (!server || !server_still_valid(server)) {
        return -EINVAL;
    }

    /* The call would wait as long again; a reconnect it began sends on. */
    if (afpc_dsi_waited_out(server) && !afp_server_reconnects_here(server)) {
        return -EIO;
    }

    if (afp_server_reconnect_is_in_progress(server)
            && !afp_server_reconnects_here(server)) {
        return -EIO;
    }

    if (*wait == DSI_DONT_WAIT) {
        return __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
               == SERVER_STATE_DISCONNECTED
               || __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE) < 0
               ? -EIO : 0;
    }

    if (*wait == DSI_DEFAULT_TIMEOUT) {
        *wait = server->dsi_default_timeout;
    }

    afp_wait_for_started_loop();

    if (server->connect_state == SERVER_STATE_DISCONNECTED) {
        char mesg[MAX_ERROR_LEN];
        unsigned int l = 0;
        unsigned int session = afp_server_session_generation(server);

        if (afp_server_is_suspended(server) || no_reconnect) {
            return -EIO;
        }

        if (afp_server_reconnect_is_in_progress(server)) {
            return -EIO;
        }

        memset(mesg, 0, sizeof(mesg));

        if (afp_server_reconnect(server, mesg, &l, MAX_ERROR_LEN) != 0) {
            if (mesg[0] != '\0') {
                log_for_client(NULL, AFPFSD, LOG_WARNING, "%s", mesg);
            } else {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Could not reconnect to %s",
                               server->server_name_printable);
            }

            return -EIO;
        }

        /* The reconnect's closes of kept forks overwrite fork_unsent. */
        if (tied) {
            fork_unsent = 1;
        }

        /* A request may name the old session's volumes; a logout names none,
         * and ends the new session. */
        if (afp_server_session_generation(server) != session
                && subcommand != afpLogout) {
            return -EIO;
        }
    }

    if (afp_server_room(server) == AFP_ROOM_BACK && !no_reconnect
            && !afp_server_reconnect_is_in_progress(server)) {
        unsigned int session = afp_server_session_generation(server);
        int closed;
        int waited;
        /* A close the server leaves unanswered ends the closes after it,
         * which are kept again, and this request. */
        afpc_dsi_mark();
        closed = afp_server_close_kept(server);
        waited = afpc_dsi_waited_out(server);
        afpc_dsi_unmark();

        /* The closes kept overwrite fork_unsent and may make a new session. */
        if (closed) {
            if (tied) {
                fork_unsent = 1;
            }

            if ((afp_server_session_generation(server) != session
                    && subcommand != afpLogout) || waited) {
                return -EIO;
            }
        }
    }

    if (__atomic_load_n(&server->fd, __ATOMIC_ACQUIRE) < 0) {
        return -EIO;
    }

    return 0;
}

/*!
 * @brief Give the calling thread's number among the senders
 *
 * A thread's ID can name another thread once its own has ended, while a
 * request it sent apart is still queued. Its number stays its own.
 *
 * @returns the number, above 0
 */
static uint64_t sender_number(void)
{
    static uint64_t last;
    static _Thread_local uint64_t own;

    if (own == 0) {
        own = __atomic_add_fetch(&last, 1, __ATOMIC_RELAXED);
    }

    return own;
}

/*!
 * @brief Whether the replay cache has no place for the thread's next request
 *
 * Caller holds request_queue_mutex.
 *
 * @param[in] server  the server
 * @returns 1 when the unanswered queued requests fill the cache and one is
 *          the calling thread's, 0 otherwise
 */
static int replay_cache_is_full(const struct afp_server *server)
{
    const uint64_t self = sender_number();
    unsigned int unanswered = 0;
    int own = 0;

    if (server->replay_cache_size == 0) {
        return 0;
    }

    for (const struct dsi_request *p = server->command_requests; p;
            p = p->next) {
        if (!p->done_waiting) {
            unanswered++;
            own = own || p->sender == self;
        }
    }

    return own && unanswered >= server->replay_cache_size;
}

/*!
 * @brief Queue a request and write its frame
 *
 * A request not written leaves the queue again.
 *
 * @param[in]     server         server to send to
 * @param[out]    request        the caller's storage for the request
 * @param[in,out] frame          head and data, whose request ID the call sets
 * @param[in]     wait           its own wait in seconds, -1 for no limit
 * @param[in]     subcommand     AFP command, or DSI's own for its exchanges
 * @param[in,out] other          destination of the reply's contents
 * @param[in]     reply_handler  the reply's parser, or NULL for the command's
 * @param[in,out] stream_buffer  buffer for a read's data, or NULL for other
 * @param[in]     tied           1 for a request tied to a fork
 * @param[in]     tie_session    that fork's session generation
 * @param[in]     apart          whether the thread sends the request apart
 * @param[in]     notice         told as it ends, or NULL; it can end unwritten
 * @returns 0, -EAGAIN with nothing queued for a full replay cache, or -EIO
 */
static int queue_frame(struct afp_server *server, struct dsi_request *request,
                       const struct dsi_frame *frame, int wait,
                       unsigned char subcommand, void *other,
                       afpc_dsi_reply_handler reply_handler,
                       struct afp_rx_buffer *stream_buffer, int tied,
                       unsigned int tie_session, int apart,
                       const struct dsi_notice *notice)
{
    struct dsi_header header;
    struct dsi_request **link;
    int dropped;
    int failed;
    int rc;
    /* The head may be unaligned. */
    memcpy(&header, frame->head, sizeof(header));
    memset(request, 0, sizeof(*request));
    request->subcommand = subcommand;
    request->dsi_command = header.command;
    request->other = other;
    request->wait = wait;
    request->sender = sender_number();
    request->reply_handler = reply_handler;
    request->stream_buffer = stream_buffer;

    if (notice) {
        request->notice = *notice;
    }

    pthread_mutex_lock(&server->request_queue_mutex);

    if (apart && replay_cache_is_full(server)) {
        server->stats.replay_cache_full++;
        pthread_mutex_unlock(&server->request_queue_mutex);
        return -EAGAIN;
    }

    /* IDs follow the order of queueing: a request kept back takes none. */
    header.requestid = take_request_id(server,
                                       &request->connection_generation);
    dropped = drop_request_under(server, ntohs(header.requestid),
                                 request->connection_generation);
    memcpy(frame->head, &header, sizeof(header));
    request->requestid = ntohs(header.requestid);
    /* Initialize before queueing so dsi_recv can signal this request safely. */
    pthread_cond_init(&request->waiting_cond, NULL);
    pthread_mutex_init(&request->waiting_mutex, NULL);

    for (link = &server->command_requests; *link; link = &(*link)->next);

    *link = request;
    server->stats.requests_pending++;
    pthread_mutex_unlock(&server->request_queue_mutex);

    if (dropped >= 0) {
        log_for_client(NULL, AFPFSD, LOG_INFO,
                       "Dropping request %d, %s: its ID is taken again",
                       request->requestid,
                       afp_get_command_name((unsigned char) dropped));
    }

    pthread_mutex_lock(&server->send_mutex);
    /* Not sent: a request failed while it waited for the lock, or one queued
     * on a connection since replaced, whose reply the receiver would drop. */
    pthread_mutex_lock(&request->waiting_mutex);
    failed = request->done_waiting
             || request->connection_generation
             != afp_server_connection_generation(server);
    pthread_mutex_unlock(&request->waiting_mutex);

    /* Nor one whose call a deadline ran out on while it waited. */
    if (afpc_dsi_waited_out(server) && !afp_server_reconnects_here(server)) {
        failed = 1;
    }

#ifdef DEBUG_DSI
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** Sending %d, %s",
                   request->requestid,
                   afp_get_command_name(request->subcommand));
#endif
    rc = failed ? -EIO : afpc_dsi_write_frame(server, frame, subcommand,
                                              tied, tie_session, request);

    if (tied) {
        fork_unsent = rc != 0;
    }

    if (rc == 0 && wait > 0) {
        afpc_dsi_set_deadline(server, request, 0);
    }

    pthread_mutex_unlock(&server->send_mutex);

    if (rc != 0) {
        afpc_dsi_remove_from_request_queue(server, request);
    }

    return rc;
}

/*!
 * @brief Give up a queued request without waiting for its reply
 *
 * The request leaves the queue at once, and a later reply to it is dropped.
 * An answer or failure that landed before it left is the result.
 *
 * @param[in]     server   the server the request went to
 * @param[in,out] request  a request afpc_dsi_send_async() sent, which the
 *                         call leaves off the queue
 * @returns the reply's result, -EIO for a request that a disconnect or a
 *          reconnect failed, or ETIMEDOUT for one given up unanswered
 */
int afpc_dsi_abandon(struct afp_server *server, struct dsi_request *request)
{
    afpc_dsi_remove_from_request_queue(server, request);
    return request->done_waiting ? request->return_code : ETIMEDOUT;
}

/*!
 * @brief Whether a queued request has its answer or its failure
 *
 * @param[in,out] request  a request sent apart and still its sender's
 * @returns 1 when afpc_dsi_wait() would not wait, 0 otherwise
 */
int afpc_dsi_ended(struct dsi_request *request)
{
    int ended;
    pthread_mutex_lock(&request->waiting_mutex);
    ended = request->done_waiting;
    pthread_mutex_unlock(&request->waiting_mutex);
    return ended;
}

/*!
 * @brief Begin a call that may wait for a lock of the mount's before it sends
 *
 * Once a deadline runs out, the thread's requests, but a reconnect's, fail
 * until the unmark; a nested call keeps the outer start.
 */
void afpc_dsi_mark(void)
{
    if (call_marks++ == 0) {
        call_mark = mark_clock();
    }
}

/*!
 * @brief End a call that afpc_dsi_mark() began
 */
void afpc_dsi_unmark(void)
{
    if (--call_marks == 0) {
        call_mark = 0;
    }
}

/*!
 * @brief Whether a deadline of the server ran out since the thread's call began
 *
 * Such a call's next request would wait as long again.
 *
 * @param[in] server  the server
 * @returns 1 when one did, 0 otherwise, and outside such a call
 */
int afpc_dsi_waited_out(const struct afp_server *server)
{
    return call_mark != 0
           && __atomic_load_n(&server->ran_out, __ATOMIC_ACQUIRE) > call_mark;
}

/*!
 * @brief Wait for a queued request's reply and take it off the queue
 *
 * An answer or failure that lands before the request leaves the queue is
 * the result, even once the wait has expired.
 *
 * @param[in]     server   the server the request went to
 * @param[in,out] request  a request afpc_dsi_send_async() sent, which the
 *                         call leaves off the queue
 * @returns the reply's result, ETIMEDOUT for a request that timed out or
 *          was dropped for its ID, or -EIO after a disconnect or reconnect
 */
int afpc_dsi_wait(struct afp_server *server, struct dsi_request *request)
{
    struct timespec start;
    int rc = 0;
#ifdef DEBUG_DSI
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "=== Waiting for response for %d %s", request->requestid,
                   afp_get_command_name(request->subcommand));
#endif
    clock_gettime(CLOCK_MONOTONIC, &start);
    pthread_mutex_lock(&request->waiting_mutex);

    while (rc == 0 && request->done_waiting == 0) {
        /* A reply moves the deadline meanwhile, sooner or later. */
        struct timespec deadline = request->deadline;
        rc = request->wait < 0
             ? pthread_cond_wait(&request->waiting_cond,
                                 &request->waiting_mutex)
             : pthread_cond_timedwait(&request->waiting_cond,
                                      &request->waiting_mutex, &deadline);

        if (rc == ETIMEDOUT && later(&request->deadline, &deadline)) {
            rc = 0;
        }
    }

    pthread_mutex_unlock(&request->waiting_mutex);
    afpc_dsi_remove_from_request_queue(server, request);

    if (request->done_waiting) {
        rc = request->return_code;
    } else if (rc == ETIMEDOUT) {
        struct timespec end;
        long waited;
        /* A request that joined a running wait waited less than its own. */
        clock_gettime(CLOCK_MONOTONIC, &end);
        waited = (long)(end.tv_sec - start.tv_sec);

        if (end.tv_nsec < start.tv_nsec) {
            waited--;
        }

        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Timed out waiting %ld second(s) for request %d, %s",
                       waited, request->requestid,
                       afp_get_command_name(request->subcommand));
        note_ran_out(server, request);
    }

#ifdef DEBUG_DSI
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "=== Done waiting for %d %s, return %d",
                   request->requestid,
                   afp_get_command_name(request->subcommand), rc);
#endif
    return rc;
}

/*!
 * @brief Wait for the replies of requests sent together, in the order sent
 *
 * Once a request goes unanswered, those sent after it are given up.
 *
 * @param[in]     server    the server the requests went to
 * @param[in,out] requests  requests afpc_dsi_send_async() sent, which the
 *                          call leaves off the queue
 * @param[in]     count     how many of them went out
 * @param[out]    results   receives each request's result
 */
void afpc_dsi_wait_all(struct afp_server *server,
                       struct dsi_request *requests, unsigned int count,
                       int *results)
{
    int unanswered = 0;

    for (unsigned int i = 0; i < count; i++) {
        results[i] = unanswered ? afpc_dsi_abandon(server, &requests[i])
                     : afpc_dsi_wait(server, &requests[i]);

        if (!unanswered && afpc_dsi_unanswered(results[i]) && i + 1 < count) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "Giving up the %u request(s) sent after request %d",
                           count - i - 1, requests[i].requestid);
        }

        unanswered = unanswered || afpc_dsi_unanswered(results[i]);
    }
}

/*!
 * @brief Send a DSI request and wait for its reply
 *
 * A request without a wait is written and not queued. The calling thread's
 * tie to a fork's session goes with its next request to the fork's server.
 *
 * @param[in]     server         server to send to
 * @param[in,out] frame          the request's head and data, as
 *                               prepare_send() takes them
 * @param[in]     wait           seconds, DSI_DEFAULT_TIMEOUT for the default,
 *                               0 for none, -1 no limit
 * @param[in]     subcommand     AFP command, or DSI's own for its exchanges
 * @param[in,out] other          destination of the reply's contents
 * @param[in]     reply_handler  parser of the reply, or NULL for the
 *                               command's own
 * @param[in,out] stream_buffer  buffer for a read's data, or NULL for other
 * @returns the reply's result, 0 without a wait, ETIMEDOUT, -EINVAL as
 *          prepare_send() gives it, or -EIO for a request with no answer
 */
static int send_frame(struct afp_server *server,
                      const struct dsi_frame *frame, int wait,
                      unsigned char subcommand, void *other,
                      afpc_dsi_reply_handler reply_handler,
                      struct afp_rx_buffer *stream_buffer)
{
    struct dsi_request request;
    unsigned int tie_session;
    int tied = take_tie(server, &tie_session);
    int rc = prepare_send(server, frame, &wait, subcommand, tied);

    if (rc != 0) {
        return rc;
    }

    if (wait == DSI_DONT_WAIT) {
        struct dsi_header header;
        pthread_mutex_lock(&server->send_mutex);
        memcpy(&header, frame->head, sizeof(header));
        header.requestid = take_request_id(server, NULL);
        memcpy(frame->head, &header, sizeof(header));
        rc = afpc_dsi_write_frame(server, frame, subcommand, tied, tie_session,
                                  NULL);
        pthread_mutex_unlock(&server->send_mutex);

        if (tied) {
            fork_unsent = rc != 0;
        }

        return rc;
    }

    rc = queue_frame(server, &request, frame, wait, subcommand, other,
                     reply_handler, stream_buffer, tied, tie_session, 0,
                     NULL);

    if (rc != 0) {
        return rc;
    }

    return afpc_dsi_wait(server, &request);
}

/*!
 * @brief Send a DSI request and wait for its reply
 *
 * @param[in]     server         server to send to
 * @param[in,out] msg            request frame, DSI header first, whose
 *                               length field the call sets
 * @param[in]     size           bytes of msg
 * @param[in]     wait           the request's own wait in seconds, as
 *                               send_frame() takes it
 * @param[in]     subcommand     AFP command, or the DSI command of DSI's own
 *                               exchanges
 * @param[in,out] other          destination of the reply's contents
 * @param[in]     reply_handler  parser of the reply, or NULL for the
 *                               command's own
 * @param[in,out] stream_buffer  buffer that receives a read's data, or NULL
 *                               for other
 * @returns what send_frame() returns
 */
int afpc_dsi_send_with_reply(struct afp_server *server, char *msg, int size,
                             int wait, unsigned char subcommand, void *other,
                             afpc_dsi_reply_handler reply_handler,
                             struct afp_rx_buffer *stream_buffer)
{
    const struct dsi_frame frame = { .head = msg, .head_len = (size_t) size };
    return send_frame(server, &frame, wait, subcommand, other, reply_handler,
                      stream_buffer);
}

/*!
 * @brief Send a DSI request and its data, and wait for its reply
 *
 * @param[in]     server      server to send to
 * @param[in,out] msg         the header and parameters, whose length field
 *                            the call sets to count the data too
 * @param[in]     size        bytes of msg
 * @param[in]     data        the data, sent as they are
 * @param[in]     data_len    bytes of data
 * @param[in]     wait        the request's own wait in seconds, as
 *                            send_frame() takes it
 * @param[in]     subcommand  the AFP command
 * @param[in,out] other       destination of the reply's contents
 * @returns what send_frame() returns
 */
int afpc_dsi_send_data(struct afp_server *server, char *msg, int size,
                       const char *data, size_t data_len, int wait,
                       unsigned char subcommand, void *other)
{
    const struct dsi_frame frame = {
        .head = msg,
        .head_len = (size_t) size,
        .data = data,
        .data_len = data_len,
    };
    return send_frame(server, &frame, wait, subcommand, other, NULL, NULL);
}

/*!
 * @brief Queue and write a frame whose reply the caller waits for apart
 *
 * @param[in]     server         server to send to
 * @param[out]    request        storage until it is waited for or abandoned
 * @param[in]     frame          the request's head and data
 * @param[in]     wait           as afpc_dsi_send_async() takes it
 * @param[in]     subcommand     AFP command
 * @param[in,out] other          destination of the reply's contents
 * @param[in]     reply_handler  the reply's parser, or NULL for the command's
 * @param[in]     notice         what the request tells once it ends, or NULL
 * @returns what afpc_dsi_send_async() returns
 */
static int send_frame_async(struct afp_server *server,
                            struct dsi_request *request,
                            const struct dsi_frame *frame, int wait,
                            unsigned char subcommand, void *other,
                            afpc_dsi_reply_handler reply_handler,
                            const struct dsi_notice *notice)
{
    unsigned int tie_session;
    int tied = take_tie(server, &tie_session);
    int rc;

    if (wait == DSI_DONT_WAIT) {
        return -EINVAL;
    }

    rc = prepare_send(server, frame, &wait, subcommand, tied);

    if (rc != 0) {
        return rc;
    }

    return queue_frame(server, request, frame, wait, subcommand, other,
                       reply_handler, NULL, tied, tie_session, 1, notice);
}

/*!
 * @brief Send a DSI request whose reply the caller waits for apart
 *
 * A request the replay cache has no place for stays with its caller, which
 * sends it after a reply it is owed.
 *
 * @param[in]     server         server to send to
 * @param[out]    request        storage for the request until
 *                               afpc_dsi_wait() or afpc_dsi_abandon() returns
 * @param[in,out] msg            request frame, DSI header first; the call
 *                               sets its length field
 * @param[in]     size           bytes of msg
 * @param[in]     wait           as send_frame() takes it, but never 0
 * @param[in]     subcommand     AFP command
 * @param[in,out] other          destination of the reply's contents
 * @param[in]     reply_handler  parser of the reply, or NULL for the
 *                               command's own
 * @returns 0 once written, -EAGAIN for no place in the replay cache, -EINVAL
 *          for a wait of 0 or an unusable server, or -EIO when not written
 */
int afpc_dsi_send_async(struct afp_server *server,
                        struct dsi_request *request, char *msg, int size,
                        int wait, unsigned char subcommand, void *other,
                        afpc_dsi_reply_handler reply_handler)
{
    const struct dsi_frame frame = { .head = msg, .head_len = (size_t) size };
    return send_frame_async(server, request, &frame, wait, subcommand, other,
                            reply_handler, NULL);
}

/*!
 * @brief Send a DSI request and its data; the caller waits for the reply apart
 *
 * The data have left the caller's buffer once the call returns.
 *
 * @param[in]     server      server to send to
 * @param[out]    request     storage until it is waited for or abandoned
 * @param[in,out] msg         the header and parameters, whose length field
 *                            the call sets to count the data too
 * @param[in]     size        bytes of msg
 * @param[in]     data        the data, sent as they are
 * @param[in]     data_len    bytes of data
 * @param[in]     wait        as afpc_dsi_send_async() takes it
 * @param[in]     subcommand  the AFP command
 * @param[in,out] other       destination of the reply's contents
 * @param[in]     notice      what the request tells once it ends, or NULL
 * @returns what afpc_dsi_send_async() returns
 */
int afpc_dsi_send_data_async(struct afp_server *server,
                             struct dsi_request *request, char *msg,
                             int size, const char *data, size_t data_len,
                             int wait, unsigned char subcommand, void *other,
                             const struct dsi_notice *notice)
{
    const struct dsi_frame frame = {
        .head = msg,
        .head_len = (size_t) size,
        .data = data,
        .data_len = data_len,
    };
    return send_frame_async(server, request, &frame, wait, subcommand, other,
                            NULL, notice);
}

/*!
 * @brief Hand a DSICommand reply to its AFP command's parser
 *
 * @param[in,out] server      the server, with the reply read so far
 * @param[in]     subcommand  the AFP command the reply answers
 * @param[in,out] other       the request's caller data
 * @returns the parser's result, or -1 for a short reply or no command
 */
int afpc_dsi_command_reply(struct afp_server* server, unsigned short subcommand,
                           void *other)
{
    if ((unsigned long) server->data_read < sizeof(struct dsi_header)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Got a short reply command, I am just ignoring it. size: %d",
                       server->data_read);
        return -1;
    }

    if (subcommand == 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Broken subcommand: %d", subcommand);
        return -1;
    }

    return afp_reply(subcommand, server, other);
}


/* This is the quantum of a server that advertises none or one out of range. */
#define DSI_DEFAULT_QUANTUM (1024U * 1024U)
/* The cap stays far below the int that holds a request frame's size. */
#define DSI_MAX_QUANTUM (256U * 1024U * 1024U)

/*!
 * @brief Read the session options of a DSIOpenSession reply
 *
 * Takes the server's request quantum, or DSI_DEFAULT_QUANTUM when it sends
 * none, 0, or one above DSI_MAX_QUANTUM. Also takes the replay cache size
 * when the server offers one, and clears it when the reply names none.
 *
 * @param[in,out] server  server whose receive buffer holds the reply
 */
void afpc_dsi_opensession_reply(struct afp_server * server)
{
    const char *p;
    int offset;
    uint8_t option_type, option_len;
    unsigned int quantum = 0;
    unsigned int cache_size = 0;
    int cached = 0;
    /* The loop parses a DSIOpenSession reply's repeated options: an
     * option_type of 1 byte, an option_len of 1 byte, and option_len bytes
     * of data. Option 0 is the server request quantum. */
    offset = sizeof(struct dsi_header);
    p = server->incoming_buffer + offset;

    while (offset + 2 <= server->data_read) {
        option_type = (uint8_t)p[0];
        option_len = (uint8_t)p[1];

        if (offset + 2 + option_len > server->data_read) {
            break;  /* Malformed option */
        }

        if (option_type == 0 && option_len == 4) {
            uint32_t wire;
            memcpy(&wire, p + 2, 4);
            quantum = ntohl(wire);
        } else if (option_type == kServerReplayCacheSize && option_len == 4) {
            /* Option for replay cache */
            uint32_t wire;
            memcpy(&wire, p + 2, 4);
            cache_size = ntohl(wire);
            cached = 1;
            log_for_client(NULL, AFPFSD, LOG_INFO,
                           "Replay cache enabled (size: %u)", cache_size);
        }

        offset += 2 + option_len;
        p += 2 + option_len;
    }

    /* A sender reads both under the queue's lock. */
    pthread_mutex_lock(&server->request_queue_mutex);
    server->replay_cache_size = cache_size;
    server->supports_replay_cache = (unsigned char) cached;
    pthread_mutex_unlock(&server->request_queue_mutex);

    if (quantum == 0 || quantum > DSI_MAX_QUANTUM) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Server quantum %u unusable, using %u",
                       quantum, DSI_DEFAULT_QUANTUM);
        quantum = DSI_DEFAULT_QUANTUM;
    }

    /* During a reconnect, other threads read the old quantum until this
     * assignment. */
    server->quantum = quantum;
}

/*!
 * @brief Read the AFP versions of a status reply
 *
 * @param[in]  p       the count byte of the list
 * @param[in]  end     the end of the reply
 * @param[out] status  receives the versions this library knows
 * @returns 0, or -EPROTO when the list runs past the reply
 */
static int parse_status_versions(const char *p, const char *end,
                                 struct afp_server_status *status)
{
    unsigned char count;
    char name[33];
    int j = 0;

    if (p >= end) {
        return -EPROTO;
    }

    count = (unsigned char) p[0];
    p++;

    for (unsigned char i = 0; i < count; i++) {
        if (p >= end || (unsigned char) *p >= end - p) {
            return -EPROTO;
        }

        p += copy_from_pascal(name, p, sizeof(name)) + 1;

        for (const struct afp_versions *v = afp_versions; v->av_name; v++) {
            if (strcmp(v->av_name, name) == 0 && j < SERVER_MAX_VERSIONS) {
                status->versions[j++] = (unsigned char) v->av_number;
                break;
            }
        }
    }

    return 0;
}

/*!
 * @brief Read the UAM names of a status reply
 *
 * @param[in]  p       the count byte of the list
 * @param[in]  end     the end of the reply
 * @param[out] status  receives the UAMs as a bitmap
 * @returns 0, or -EPROTO when the list runs past the reply
 */
static int parse_status_uams(const char *p, const char *end,
                             struct afp_server_status *status)
{
    unsigned char count;
    char name[AFP_UAM_LENGTH + 1];

    if (p >= end) {
        return -EPROTO;
    }

    count = (unsigned char) p[0];
    p++;

    for (unsigned char i = 0; i < count; i++) {
        if (p >= end || (unsigned char) *p >= end - p) {
            return -EPROTO;
        }

        p += copy_from_pascal(name, p, sizeof(name)) + 1;
        status->supported_uams |= uam_string_to_bitmap(name);
    }

    return 0;
}

/*!
 * @brief Test whether a Pascal string at an offset lies within a block
 *
 * @param[in] data    the block
 * @param[in] size    bytes of the block
 * @param[in] offset  the string's offset in the block
 * @returns 1 when its length byte and its bytes lie within the block
 */
static int pascal_within(const char *data, size_t size, size_t offset)
{
    return offset < size
           && (size_t)(unsigned char) data[offset] < size - offset;
}

/*!
 * @brief Read an FPGetSrvrInfo reply into status
 *
 * Every server sends the signature's offset whatever kSrvrSig says; afpd
 * sends all four offsets whatever its flags, other servers those flagged.
 *
 * @param[in]  buf     the reply, DSI header first
 * @param[in]  len     bytes of buf
 * @param[out] status  the server's names, type, versions, UAMs, flags,
 *                     signature and icon
 * @returns 0, or -EPROTO for a reply cut short or pointing past its end
 */
int afpc_dsi_parse_status(const char *buf, size_t len,
                          struct afp_server_status *status)
{
    const struct {
        struct dsi_header dsi __attribute__((__packed__));
        uint16_t machine_offset;
        uint16_t version_offset;
        uint16_t uams_offset;
        uint16_t icon_offset;
        uint16_t flags;
    } __attribute__((__packed__)) *head = (const void *) buf;
    const char *data = buf + sizeof(struct dsi_header);
    size_t size;
    size_t at;
    uint16_t offset;
    int all;
    memset(status, 0, sizeof(*status));

    if (len < sizeof(*head)) {
        return -EPROTO;
    }

    /* Each offset is checked as a number before a pointer is made of it. */
    size = len - sizeof(struct dsi_header);
    offset = ntohs(head->machine_offset);

    if (!pascal_within(data, size, offset)) {
        return -EPROTO;
    }

    copy_from_pascal(status->machine_type, data + offset,
                     sizeof(status->machine_type));

    if (ntohs(head->version_offset) >= size
            || ntohs(head->uams_offset) >= size
            || parse_status_versions(data + ntohs(head->version_offset),
                                     data + size, status) != 0
            || parse_status_uams(data + ntohs(head->uams_offset), data + size,
                                 status) != 0) {
        return -EPROTO;
    }

    /* The icon and its mask are optional. */
    offset = ntohs(head->icon_offset);

    if (offset > 0) {
        if (size < AFP_SERVER_ICON_LEN
                || offset > size - AFP_SERVER_ICON_LEN) {
            return -EPROTO;
        }

        memcpy(status->icon, data + offset, AFP_SERVER_ICON_LEN);
    }

    status->flags = ntohs(head->flags);
    at = sizeof(*head) - sizeof(struct dsi_header);

    if (!pascal_within(data, size, at)) {
        return -EPROTO;
    }

    at += copy_from_pascal(status->server_name, data + at,
                           sizeof(status->server_name)) + 1U;
    /* Offsets start on an even byte; afpd's machine type follows all four. */
    at += at & 1U;
    all = ntohs(head->machine_offset) == at + 8;

    if (at + 2 > size) {
        return -EPROTO;
    }

    memcpy(&offset, data + at, sizeof(offset));
    offset = ntohs(offset);
    at += 2;

    if (offset != 0) {
        if (size < AFP_SIGNATURE_LEN || offset > size - AFP_SIGNATURE_LEN) {
            return -EPROTO;
        }

        memcpy(status->signature, data + offset, AFP_SIGNATURE_LEN);
    }

    if (all || (status->flags & kSupportsTCP)) {
        at += 2;
    }

    if (all || (status->flags & kSupportsDirServices)) {
        at += 2;
    }

    offset = 0;

    if (status->flags & kSupportsUTF8SrvrName) {
        if (at + 2 > size) {
            return -EPROTO;
        }

        memcpy(&offset, data + at, sizeof(offset));
        offset = ntohs(offset);
    }

    if (offset != 0) {
        uint16_t name_len;

        if (size < 2 || offset > size - 2) {
            return -EPROTO;
        }

        memcpy(&name_len, data + offset, sizeof(name_len));
        name_len = ntohs(name_len);

        if (name_len > size - 2 - offset) {
            return -EPROTO;
        }

        if (name_len > sizeof(status->server_name_utf8) - 1) {
            name_len = sizeof(status->server_name_utf8) - 1;
        }

        memcpy(status->server_name_utf8, data + offset + 2, name_len);
        convert_utf8dec_to_utf8pre(status->server_name_utf8, name_len,
                                   status->server_name_printable,
                                   AFP_SERVER_NAME_UTF8_LEN);
    } else {
        convert_mac_roman_to_utf8(status->server_name,
                                  (int) strlen(status->server_name),
                                  status->server_name_printable,
                                  AFP_SERVER_NAME_UTF8_LEN);
    }

    return 0;
}

/* The seconds a server has to answer the status request. */
#define AFP_STATUS_WAIT 60
/* The longest status reply read; names, UAMs and an icon fit in far less. */
#define AFP_STATUS_MAX_LEN 16384U

/*!
 * @brief Read exactly len bytes before a deadline
 *
 * @param[in]  fd        the socket
 * @param[out] buf       receives the bytes
 * @param[in]  len       bytes to read
 * @param[in]  deadline  when the bytes are due, on CLOCK_MONOTONIC
 * @returns 0, or a negative errno: -ETIMEDOUT when the deadline passes
 *          first, -EIO when the connection ends or fails
 */
static int read_within(int fd, char *buf, size_t len,
                       const struct timespec *deadline)
{
    struct pollfd pfd = { fd, POLLIN, 0 };
    size_t done = 0;

    while (done < len) {
        struct timespec now;
        ssize_t n;
        int left;
        int ret;
        clock_gettime(CLOCK_MONOTONIC, &now);
        left = (int)((deadline->tv_sec - now.tv_sec) * 1000
                     + (deadline->tv_nsec - now.tv_nsec) / 1000000);

        if (left <= 0) {
            return -ETIMEDOUT;
        }

        ret = poll(&pfd, 1, left);

        if (ret < 0 && errno == EINTR) {
            continue;
        }

        if (ret <= 0) {
            return ret == 0 ? -ETIMEDOUT : -EIO;
        }

        n = read(fd, buf + done, len - done);

        if (n < 0 && errno == EINTR) {
            continue;
        }

        if (n <= 0) {
            return -EIO;
        }

        done += (size_t) n;
    }

    return 0;
}

/*!
 * @brief Ask a connected server for its status and read the reply
 *
 * @param[in]  fd      the connected socket
 * @param[out] status  what the server reports
 * @returns 0, or a negative errno: -EIO for a connection that ends,
 *          -ETIMEDOUT for a server that does not answer in time, -EBUSY
 *          for a server at its connection cap, -EPROTO for a reply that is
 *          not a status, -ENOMEM for a reply that cannot be held
 */
int afpc_dsi_getstatus(int fd, struct afp_server_status *status)
{
    struct dsi_header header;
    struct timespec deadline;
    uint32_t length;
    char *reply;
    size_t written = 0;
    int rc;
    memset(&header, 0, sizeof(header));
    header.command = DSI_DSIGetStatus;
    header.requestid = htons(1);

    while (written < sizeof(header)) {
        ssize_t n = send(fd, (char *) &header + written,
                         sizeof(header) - written, MSG_NOSIGNAL);

        if (n < 0 && errno == EINTR) {
            continue;
        }

        if (n <= 0) {
            return -EIO;
        }

        written += (size_t) n;
    }

    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += AFP_STATUS_WAIT;
    rc = read_within(fd, (char *) &header, sizeof(header), &deadline);

    if (rc < 0) {
        return rc;
    }

    length = ntohl(header.length);

    /* afpd at its cap answers any connection with a DSIOpenSession refusal. */
    if (header.flags == DSI_REPLY && header.command == DSI_DSIOpenSession
            && ntohl((uint32_t) header.return_code.error_code)
            == DSIERR_SERVBUSY) {
        return -EBUSY;
    }

    if (header.flags != DSI_REPLY || header.command != DSI_DSIGetStatus
            || length > AFP_STATUS_MAX_LEN) {
        return -EPROTO;
    }

    if ((reply = malloc(sizeof(header) + length)) == NULL) {
        return -ENOMEM;
    }

    memcpy(reply, &header, sizeof(header));

    if (length > 0) {
        rc = read_within(fd, reply + sizeof(header), length, &deadline);

        if (rc < 0) {
            free(reply);
            return rc;
        }
    }

    rc = afpc_dsi_parse_status(reply, sizeof(header) + length, status);
    free(reply);
    return rc;
}


/*!
 * @brief Treat the server's DSICloseSession as a transport loss
 *
 * @param[in,out] server  server that closed the session
 */
void afpc_dsi_incoming_closesession(struct afp_server *server)
{
    afp_server_token_ended(server);
    /* A detach would wait on replies only this thread reads and free FUSE's
     * records; the volumes stay for a reconnect into a new session. */
    loop_disconnect(server);
}

/*!
 * @brief Answer the server's tickle with one
 *
 * @param[in,out] server  server that sent the tickle
 */
void afpc_dsi_incoming_tickle(struct afp_server * server)
{
    afpc_dsi_tickle_unless_busy(server);
}


/*!
 * @brief Act on an attention the server sent, on a thread of its own
 *
 * @param[in] other  the attention's context, freed with its server hold
 * @returns NULL
 */
void *afpc_dsi_incoming_attention(void *other)
{
    struct dsi_attention_context *context = other;
    struct afp_server * server = context->server;
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t flags;
    } __attribute__((__packed__)) *packet = (void *) context->packet;
    unsigned short flags = 0;
    char mesg[AFP_LOGINMESG_LEN];
    unsigned char shutdown = 0;
    unsigned char mins = 0;
    unsigned char checkmessage = 0;
    memset(mesg, 0, AFP_LOGINMESG_LEN);

    /* The logic here's undocumented.  If we get an attention packet and
       there's no flag, then go check the message.  Also, go check the
       the message if there is a flag and we have the AFPATTN_MESG flag.
       Checked on netatalk 2.0.3. */

    /* It's a bit tough to find docs on this, but I found it at:

    http://web.archive.org/web/20010806173437/developer.apple.com/techpubs/macosx/Networking/AFPClient/AFPClient-15.html

    */

    if (ntohl(packet->header.length) >= 2) {
        flags = ntohs(packet->flags);

        if (flags & AFPATTN_MESG) {
            checkmessage = 1;
        }

        if (flags & (AFPATTN_CRASH | AFPATTN_SHUTDOWN)) {
            shutdown = 1;
        }

        mins = flags & 0xff;
    } else {
        checkmessage = 1;
    }

    unsigned int current_generation = afp_server_connection_generation(server);

    if (context->connection_generation != current_generation) {
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "Ignoring stale attention packet from connection generation %u (current: %u)",
                       context->connection_generation,
                       current_generation);
        afp_server_release(server);
        free(context);
        return NULL;
    }

    if (checkmessage) {
        afp_getsrvrmsg(server, AFPMESG_SERVER,
                       ((server->using_version && server->using_version->av_number >= 30) ? 1 : 0),
                       DSI_DEFAULT_TIMEOUT, mesg);

        if (memcmp(mesg, "The server is going down for maintenance.", 41) == 0) {
            shutdown = 1;
        }
    }

    if (shutdown) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "Got a shutdown notice in packet %d, going down in %d mins",
                       ntohs(packet->header.requestid), mins);

        /* What the open files hold lands first; a drain may reconnect. */
        if (context->connection_generation
                == afp_server_connection_generation(server)) {
            afp_server_drain_writes(server);
        }

        current_generation = afp_server_connection_generation(server);

        if (context->connection_generation == current_generation) {
            loop_disconnect(server);
        } else {
            log_for_client(NULL, AFPFSD, LOG_DEBUG,
                           "Ignoring stale shutdown notice from connection generation %u (current: %u)",
                           context->connection_generation,
                           current_generation);
        }
    }

    afp_server_release(server);
    free(context);
    return NULL;
}


/*!
 * @brief Find the queued request a reply answers, and hold it
 *
 * IDs restart at a reconnect without a replay cache: the connection and the
 * DSI command match too. Its sender waits until the receiver lets it go.
 *
 * @param[in,out] server      server whose queue to search
 * @param[in]     request_id  the reply's request ID
 * @param[in]     generation  the generation of the reply's connection
 * @param[in]     command     the reply's DSI command
 * @param[in]     under_way   whether part of the reply's payload is taken;
 *                            the rest goes only to the request it began with
 * @returns the request, or NULL when none waits for the reply
 */
static struct dsi_request *afpc_dsi_find_request(struct afp_server *server,
                                                 unsigned short request_id,
                                                 unsigned int generation,
                                                 unsigned char command,
                                                 int under_way)
{
    struct dsi_request *p;
    pthread_mutex_lock(&server->request_queue_mutex);

    for (p = server->command_requests; p; p = p->next) {
        if (!p->done_waiting && request_id == p->requestid
                && p->connection_generation == generation
                && p->dsi_command == command) {
            if (under_way && !p->replying) {
                break;
            }

            p->replying = 1;
            p->receiving = 1;
            pthread_mutex_unlock(&server->request_queue_mutex);
            return p;
        }
    }

    /* A reply to no request shows the server at work all the same. */
    restart_waits(server, generation);
    pthread_mutex_unlock(&server->request_queue_mutex);
    return NULL;
}

/*!
 * @brief Let a request afpc_dsi_find_request() holds go to its sender
 *
 * @param[in,out] server   server whose queue holds the request
 * @param[in,out] request  the request, which the call no longer touches
 */
static void afpc_dsi_release_request(struct afp_server *server,
                                     struct dsi_request *request)
{
    pthread_mutex_lock(&server->request_queue_mutex);
    request->receiving = 0;
    pthread_cond_broadcast(&server->request_queue_cond);
    pthread_mutex_unlock(&server->request_queue_mutex);
}

/* afpc_dsi_read()'s answer for a read that gives the pass no bytes: the
 * connection was replaced during it, or none waited. */
#define DSI_READ_NONE (-2)

/*!
 * @brief Take the bytes that wait on the connection a receive began on
 *
 * The read never waits: a socket reports readable below its mark once its
 * buffer fills, and a read waiting there for the mark is not woken by the
 * fewer bytes it lacks, which would hold the loop thread. Bytes read after
 * a connect has replaced the connection belong to no stream this side still
 * follows.
 *
 * @param[in]  server      server whose stream to read
 * @param[in]  fd          the connection's descriptor
 * @param[in]  generation  the connection's generation
 * @param[out] buf         receives the bytes
 * @param[in]  len         bytes to read at most
 * @returns what recv() returns, or DSI_READ_NONE
 */
static ssize_t afpc_dsi_read(struct afp_server *server, int fd,
                             unsigned int generation, void *buf, size_t len)
{
    ssize_t ret;

    do {
        ret = recv(fd, buf, len, MSG_DONTWAIT);
    } while (ret < 0 && errno == EINTR);

    if (afp_server_connection_generation(server) != generation
            || (ret < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))) {
        return DSI_READ_NONE;
    }

    return ret;
}

/* The bytes of a payload a connection gathers before the loop wakes for
 * them, while they arrive slower than the loop takes them. */
#define DSI_RX_BATCH 65536

/*!
 * @brief Have the socket report readable once the bytes the next pass needs
 *        are there
 *
 * A pass for each segment of a payload costs the loop thread a wakeup and a
 * read. With part of a payload taken, the socket holds back for the rest:
 * at most DSI_RX_BATCH, so the loop takes a long payload while it arrives,
 * and at most half the receive buffer, which the peer's window always
 * admits. Between frames, and after a pass that took two batches, whose
 * bytes arrive faster than the loop takes them, it reports the first byte.
 * A socket that refuses a mark, as Solaris 11's does, is asked once per
 * connection. Refused while it holds back for more than a byte, it must
 * report the first byte again, or a shorter frame would never wake the
 * loop.
 *
 * @param[in,out] server  server whose receive state names the bytes awaited
 * @param[in]     fd      the connection's descriptor
 * @param[in]     took    bytes the pass took
 * @returns 0, or -1 where the socket holds back for more than a byte and
 *          refuses one byte
 */
static int afpc_dsi_await(struct afp_server *server, int fd, uint64_t took)
{
    const struct dsi_header *header = (void *) server->incoming_buffer;
    size_t awaited = 1;
    int rcvbuf = 0;
    socklen_t len = sizeof(rcvbuf);
    int held = server->rx_lowat;
    int mark;

    if (held < 0) {
        return 0;
    }

    if (server->discard_remaining > 0) {
        awaited = min(server->discard_remaining, (size_t) server->bufsize);
    } else if ((size_t) server->data_read >= sizeof(*header)) {
        size_t taken = server->stream_read + (size_t) server->data_read
                       - sizeof(*header);

        if (taken > 0) {
            awaited = ntohl(header->length) - taken;
        }
    }

    if (awaited > 1) {
        if (took >= 2 * DSI_RX_BATCH
                || getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, &len) != 0) {
            awaited = 1;
        } else {
            awaited = min(min(awaited, (size_t) DSI_RX_BATCH),
                          (size_t) rcvbuf / 2);
        }
    }

    mark = (int) max(awaited, (size_t) 1);

    if (mark == held) {
        return 0;
    }

    if (setsockopt(fd, SOL_SOCKET, SO_RCVLOWAT, &mark, sizeof(mark)) == 0) {
        server->rx_lowat = mark;
        return 0;
    }

    server->rx_lowat = -1;
    mark = 1;

    if (held > 1 && setsockopt(fd, SOL_SOCKET, SO_RCVLOWAT, &mark,
                               sizeof(mark)) != 0) {
        return -1;
    }

    return 0;
}

/*!
 * @brief Whether a DSI command byte names a command DSI defines
 *
 * @param[in] command  the header's command byte
 * @returns 1 for a defined command, 0 for another
 */
static int afpc_dsi_command_is_defined(uint8_t command)
{
    switch (command) {
    case DSI_DSICloseSession:
    case DSI_DSICommand:
    case DSI_DSIGetStatus:
    case DSI_DSIOpenSession:
    case DSI_DSITickle:
    case DSI_DSIWrite:
    case DSI_DSIAttention:
        return 1;

    default:
        return 0;
    }
}

/*!
 * @brief Read the next piece of the stream, and serve a frame it completes
 *
 * @param[in,out] server      server whose stream to read
 * @param[in]     fd          the connection's descriptor
 * @param[in]     generation  the connection's generation
 * @param[out]    found       receives the request the call holds, or NULL
 * @returns 0, or -1 for a stream that has ended or lost its framing
 */
static int afpc_dsi_recv_frame(struct afp_server *server, int fd,
                               unsigned int generation,
                               struct dsi_request **found)
{
    struct dsi_header * header = (void *) server->incoming_buffer;
    struct dsi_request * request = NULL;
#ifdef DEBUG_DSI
    int rc;
#endif
    size_t amount_to_read = 0;
    ssize_t ret;
    unsigned char runt_packet = 0;
    int result = 0;
    size_t payload_length;
    size_t payload_read;
    size_t payload_remaining;

    /* The rest of a frame being dropped, one that did not fit the buffer
     * or a read reply whose request left the queue while it streamed, is
     * read and dropped in buffer-sized pieces, one piece per call. */
    if (server->discard_remaining > 0) {
        amount_to_read = min(server->discard_remaining,
                             (size_t)server->bufsize);
        ret = afpc_dsi_read(server, fd, generation, server->incoming_buffer,
                            amount_to_read);

        if (ret == DSI_READ_NONE) {
            return 0;
        }

        if (ret < 0) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "dsi_recv: read() error dropping a frame on fd=%d: %s (errno=%d)",
                           fd, strerror(errno), errno);
            return -1;
        }

        if (ret == 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "dsi_recv: connection closed while dropping a frame (EOF on fd=%d)",
                           fd);
            return -1;
        }

        server->stats.rx_bytes += ret;
        server->discard_remaining -= ret;
        return 0;
    }

    /* Make sure we have at least one  header */
    if ((size_t)server->data_read < sizeof(struct dsi_header)) {
        amount_to_read = sizeof(struct dsi_header) - server->data_read;
#ifdef DEBUG_DSI
        log_for_client(NULL, AFPFSD, LOG_DEBUG, "<<< read() for dsi, %zu bytes",
                       amount_to_read);
#endif
        ret = afpc_dsi_read(server, fd, generation,
                            server->incoming_buffer + server->data_read,
                            amount_to_read);

        if (ret == DSI_READ_NONE) {
            return 0;
        }

        if (ret < 0) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "dsi_recv: read() error on fd=%d: %s (errno=%d)",
                           fd, strerror(errno), errno);
            return -1;
        }

        if (ret == 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "dsi_recv: connection closed by server (EOF on fd=%d, data_read=%d/%zu)",
                           fd, server->data_read, sizeof(struct dsi_header));
            return -1;
        }

        server->stats.rx_bytes += ret;
        server->data_read += ret;

        if ((server->data_read == sizeof(struct dsi_header)) &&
                (ntohl(header->length) == 0)) {
            goto gotenough;
        }

        return 0;
        /* We'll get the rest of the packet next time */
    }

gotenough:

    /* Flags that are neither a request's nor a reply's, or a command DSI
     * does not define, are bytes of no frame. */
    if ((header->flags != DSI_REQUEST && header->flags != DSI_REPLY)
            || !afpc_dsi_command_is_defined(header->command)) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "dsi_recv: no DSI frame has flags %u and command %u",
                       header->flags, header->command);
        return -1;
    }

    /* A reply names a request of this side's queue. A request from the
     * server carries the server's own id sequence, so the queue is not
     * searched for it: a tickle whose id equals a pending request's would
     * otherwise be taken for that request's reply. */
    if (header->flags == DSI_REPLY) {
        if (afp_server_room(server) == AFP_ROOM_AWAITED) {
            afp_server_answers_again(server);
        }

        request = afpc_dsi_find_request(server, ntohs(header->requestid),
                                        generation, header->command,
                                        server->stream_read > 0
                                        || (size_t) server->data_read
                                        > sizeof(struct dsi_header));
        *found = request;

        if (!request) {
            /* A request given up, timed out or dropped leaves its reply,
             * or the rest of it, this way. */
            log_for_client(NULL, AFPFSD, LOG_INFO,
                           "I have no idea what this is a reply to, id %d",
                           ntohs(header->requestid));
            runt_packet = 1;
            server->stats.runt_packets++;
        }
    } else if (header->command != DSI_DSICloseSession
               && header->command != DSI_DSITickle
               && header->command != DSI_DSIAttention) {
        /* The server sends those three as requests and nothing else. */
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "Dropping a frame with flags %u, command %u, id %d",
                       header->flags, header->command,
                       ntohs(header->requestid));
        runt_packet = 1;
        server->stats.runt_packets++;
    }

    /* Check if this is a stale reply from an old connection */
    unsigned int current_generation = afp_server_connection_generation(server);

    if (request
            && request->connection_generation != current_generation) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Discarding stale reply id %d from connection generation %u (current: %u)",
                       ntohs(header->requestid), request->connection_generation,
                       current_generation);
        runt_packet = 1;
        server->stats.runt_packets++;
        request = NULL;
    }

    if (request) {
        result = (int) ntohl(header->return_code.error_code);
    }

    /* If it is a read, read in as much as we can */
    if ((request) &&
            ((request->subcommand == afpRead) ||
             (request->subcommand == afpReadExt))) {
        struct afp_rx_buffer *buf = request->stream_buffer
                                        ? request->stream_buffer
                                        : request->other;
        unsigned int announced = ntohl(header->length);
        unsigned int newmax;

        if ((server->data_read == sizeof(struct dsi_header))
                && (announced == 0)) {
            server->data_read = 0;
            goto out;
        }

        if ((!buf) || (!buf->maxsize)) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "No buffer allocated for incoming data");
            return -1;
        }

        /* The reply streams into the buffer across calls. A reply that
         * announces fewer bytes than the buffer holds, or more than it
         * can take, has put the stream out of step. */
        if (announced < buf->size || announced > buf->maxsize) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "dsi_recv: read reply of %u bytes, %u read into a buffer of %u",
                           announced, buf->size, buf->maxsize);
            return -1;
        }

        newmax = buf->maxsize - buf->size;

        if (newmax > announced - buf->size) {
            newmax = announced - buf->size;
        }

#ifdef DEBUG_DSI
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "<<< read() in response to a request, %d bytes", newmax);
#endif
        ret = afpc_dsi_read(server, fd, generation, buf->data + buf->size,
                            newmax);

        if (ret == DSI_READ_NONE) {
            return 0;
        }

        if (ret < 0) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "dsi_recv: read() error in afpRead response on fd=%d: %s (errno=%d)",
                           fd, strerror(errno), errno);
            return -1;
        }

        if (ret == 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "dsi_recv: connection closed during afpRead response (EOF on fd=%d)",
                           fd);
            return -1;
        }

        server->stats.rx_bytes += ret;
        buf->size += ret;
        server->stream_read += ret;

        if (ntohl(header->length) != buf->size) {
            return 0;
        }

        server->stream_read = 0;

        /* The header's pass reads no byte past the header. */
        if (server->data_read != sizeof(struct dsi_header)) {
            goto error;
        }

        server->data_read = 0;
        goto out;
    } else {
        /* Okay, so it isn't a response to an afpRead or afpReadExt */
        if (((server->data_read == sizeof(struct dsi_header)) &&
                (ntohl(header->length) == 0))) {
            /* A dropped frame without a payload has nothing left to read. */
            if (runt_packet) {
                goto after_processing;
            }

            goto process_packet;
        }

        payload_length = ntohl(header->length);
        payload_read = server->data_read - sizeof(struct dsi_header);

        /* A read reply whose request is gone streamed part of its payload
         * into that request's buffer; the rest is read and dropped. */
        if (server->stream_read > 0) {
            server->discard_remaining = payload_length - server->stream_read;
            server->stream_read = 0;
            server->data_read = 0;
            goto out;
        }

        if (payload_length > (size_t)server->bufsize - sizeof(
                    struct dsi_header)) {
            /* No read asks for more than the quantum, so no frame longer
             * than both it and the buffer is one. */
            if (payload_length > server->quantum) {
                log_for_client(NULL, AFPFSD, LOG_ERR,
                               "dsi_recv: a DSI payload of %zu bytes is over the quantum of %u, id %d",
                               payload_length, server->quantum,
                               ntohs(header->requestid));
                return -1;
            }

            /* A late reply to a read carries more than the buffer holds: the
             * rest is dropped. With no request to fail it is no warning. */
            log_for_client(NULL, AFPFSD, request ? LOG_WARNING : LOG_INFO,
                           "dsi_recv: dropping a DSI payload of %zu bytes over the receive buffer's %zu, id %d",
                           payload_length,
                           (size_t)server->bufsize - sizeof(struct dsi_header),
                           ntohs(header->requestid));
            result = -EIO;
            server->discard_remaining = payload_length - payload_read;
            server->data_read = 0;
            goto out;
        }

        if (payload_read > payload_length) {
            goto error;
        }

        payload_remaining = payload_length - payload_read;

        if (payload_remaining == 0) {
            goto process_packet;
        }

        amount_to_read = min(payload_remaining,
                             (size_t)server->bufsize - server->data_read);
#ifdef DEBUG_DSI
        log_for_client(NULL, AFPFSD, LOG_DEBUG, "<<< read() of rest of AFP, %zu bytes",
                       amount_to_read);
#endif
        ret = afpc_dsi_read(server, fd, generation,
                            server->incoming_buffer + server->data_read,
                            amount_to_read);

        if (ret == DSI_READ_NONE) {
            return 0;
        }

        if (ret < 0) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "dsi_recv: read() error reading AFP packet on fd=%d: %s (errno=%d)",
                           fd, strerror(errno), errno);
            return -1;
        }

        if (ret == 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "dsi_recv: connection closed while reading AFP packet (EOF on fd=%d)",
                           fd);
            return -1;
        }

        server->stats.rx_bytes += ret;
        server->data_read += ret;

        if ((unsigned long) server->data_read < (ntohl(header->length) + sizeof(
                                                     *header))) {
            return 0;
        }
    }

    if (runt_packet) {
        goto after_processing;
    }

process_packet:
    /* At this point, we have a full DSI packet
       (or, for an afpRead, just the header and the data's been
        dumped in the preallocated buffer */
#ifdef DEBUG_DSI
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "<<< Handling DSI command %d, request id %d",
                   header->command, ntohs(header->requestid));
#endif

    switch (header->command) {
    case DSI_DSICloseSession:
        afpc_dsi_incoming_closesession(server);
        break;

    case DSI_DSIOpenSession:

        /* A busy refusal carries no session options. */
        if (request && result == 0) {
            afpc_dsi_opensession_reply(server);
        }

        break;

    case DSI_DSITickle:
        afpc_dsi_incoming_tickle(server);
        break;

    case DSI_DSIWrite:
    case DSI_DSICommand:
        if (!runt_packet) {
            int reply_result;

            if (request->reply_handler) {
                reply_result = request->reply_handler(
                                   server, server->incoming_buffer,
                                   (unsigned int)server->data_read,
                                   request->other);
            } else {
                reply_result = afpc_dsi_command_reply(
                                   server, request->subcommand,
                                   request->other);
            }

            if (reply_result != 0 && result == 0) {
                result = reply_result;
            }
        }

        break;

    case DSI_DSIAttention: {
        pthread_t thread;
        struct dsi_attention_context *context;
        size_t packet_len = server->data_read;
        context = malloc(sizeof(*context) + packet_len);

        if (!context) {
            goto error;
        }

        context->server = server;
        context->connection_generation = afp_server_connection_generation(server);
        memcpy(context->packet, server->incoming_buffer, packet_len);
        afp_server_hold(server);

        if (pthread_create(&thread, NULL, afpc_dsi_incoming_attention,
                           context) == 0) {
            pthread_detach(thread);
        } else {
            afp_server_release(server);
            free(context);
        }
    }
    break;

    default:
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "Unknown DSI command %i", header->command);
        goto error;
    }

after_processing:

    if ((unsigned long) server->data_read == ntohl(header->length) + sizeof(
                *header)) {
        /* The most common case */
        server->data_read = 0;
    } else {
        unsigned int packet_size = ntohl(header->length) + sizeof(*header);
        unsigned int size_to_copy;

        if ((unsigned int)server->data_read < packet_size) {
            goto error;
        }

        size_to_copy = server->data_read - packet_size;
        memmove(server->incoming_buffer,
                server->incoming_buffer + packet_size,
                size_to_copy);
        server->data_read = size_to_copy;
    }

out:
#ifdef DEBUG_DSI
    rc = ntohl(header->return_code.error_code);
#endif

    if (request) {
#ifdef DEBUG_DSI
        log_for_client(NULL, AFPFSD, LOG_DEBUG, "<<< Found request %d, %s",
                       request->requestid,
                       afp_get_command_name(request->subcommand));
#endif
#ifdef DEBUG_DSI
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "<<< Signalling %d, returning %d or %d", request->requestid,
                       result, rc);
#endif
        /* A disconnect or flush that ended the wait first keeps its result. */
        pthread_mutex_lock(&server->request_queue_mutex);
        /* The receiver lets the request go before its sender wakes. */
        request->receiving = 0;
        pthread_cond_broadcast(&server->request_queue_cond);
        *found = NULL;
        end_request(request, result);
        /* The server is at work, whether the reply is collected or not. */
        restart_waits(server, request->connection_generation);
        pthread_mutex_unlock(&server->request_queue_mutex);
    }

    return 0;
error:
#ifdef DEBUG_DSI
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "Returning from dsi_recv with an error");
#endif
    return -1;
}

/*!
 * @brief Read the next piece of a server's stream, as the loop thread does
 *
 * The receive state describes the stream of one connection, and a new
 * connection starts it afresh. The descriptor and generation are read
 * together, so a connect that has taken the descriptor or replaced the
 * connection meanwhile leaves the call nothing to read, as does a
 * disconnect that has taken it. The pass never waits for bytes, and leaves
 * the socket holding back for those the next pass needs.
 *
 * @param[in,out] server  server whose descriptor is ready
 * @returns 0, or -1 for a stream that has ended or lost its framing, or whose
 *          socket would hold back its next frame
 */
int afpc_dsi_recv(struct afp_server * server)
{
    struct dsi_request *found = NULL;
    unsigned int generation = afp_server_connection_generation(server);
    int fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    uint64_t before;
    int ret;

    if (fd < 0 || afp_server_connection_generation(server) != generation) {
        return 0;
    }

    if (server->rx_generation != generation) {
        server->data_read = 0;
        server->discard_remaining = 0;
        server->stream_read = 0;
        server->rx_lowat = 1;
        server->rx_generation = generation;
    }

    before = server->stats.rx_bytes;
    ret = afpc_dsi_recv_frame(server, fd, generation, &found);

    if (found) {
        afpc_dsi_release_request(server, found);
    }

    if (ret != 0) {
        return ret;
    }

    /* A connection a connect has replaced is not the pass's to end. */
    if (afpc_dsi_await(server, fd, server->stats.rx_bytes - before) != 0
            && afp_server_connection_generation(server) == generation) {
        return -1;
    }

    return 0;
}
