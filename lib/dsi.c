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
 * @brief DSI framing, the request ring and reply dispatch of a session
 *
 * The DSI layer, the bottom of libafpclient, with the event loop beside it.
 * Lane: DSI, under every other lane.
 * Northbound: the protocol and session layers, mid and low levels, fork list,
 * rings, event loop, status text and the public transport's raw command.
 * Southbound: the server's TCP connection.
 */

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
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

/* A frame of more than one piece holds its partial segments; where ending the
 * hold sends nothing, its last piece leaves in a send of its own */
#define DSI_PIECE (64U * 1024U)
/* A send takes at most 1 MiB and a frame's head, so the oldest request's
 * frame of a larger quantum restarts the reply clock at least every MiB */
#define DSI_SEND_DATA (1024U * 1024U)

/* What holds a frame's partial segments back, its value while it holds, and
 * whether ending it sends them; where not, it ends before the last send */
#if (defined(__linux__) || defined(__sun)) && defined(TCP_CORK)
#define DSI_HOLD TCP_CORK
#define DSI_HOLDING 1
#define DSI_RELEASE_SENDS 1
#elif defined(__APPLE__) && defined(TCP_NOPUSH)
#define DSI_HOLD TCP_NOPUSH
#define DSI_HOLDING 1
#define DSI_RELEASE_SENDS 0
#define DSI_HOLD_NEEDS_ROOM 1
#elif defined(__NetBSD__) || defined(__DragonFly__)
/* Nagle's rule: no partial segment leaves while sent data is unanswered */
#define DSI_HOLD TCP_NODELAY
#define DSI_HOLDING 0
#define DSI_RELEASE_SENDS 0
#elif (defined(__FreeBSD__) || defined(__OpenBSD__)) && defined(TCP_NOPUSH)
#define DSI_HOLD TCP_NOPUSH
#define DSI_HOLDING 1
#define DSI_RELEASE_SENDS 1
#define DSI_HOLD_NEEDS_ROOM 1
#else
#define DSI_RELEASE_SENDS 1
#endif

static int afpc_dsi_write_frame(struct afp_server *server, int fd,
                                const struct dsi_frame *frame,
                                unsigned char command, const uint64_t *turn);
static unsigned int deadline_length(const struct dsi_ring *ring,
                                    unsigned int generation,
                                    const struct dsi_slot *head);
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
 * @brief Whether a connection generation is newer than another
 *
 * @param[in] a  the generation tested
 * @param[in] b  the generation it is tested against
 * @returns 1 when a is newer than b, across a wrap, 0 otherwise
 */
static int newer(unsigned int a, unsigned int b)
{
    return (int)(a - b) > 0;
}

/*!
 * @brief Restart a connection's reply clock, which the deadline counts from
 *
 * The caller holds the state lock.
 *
 * @param[in,out] server  the server
 */
static void restart_clock(struct afp_server *server)
{
    clock_gettime(CLOCK_MONOTONIC, &server->ring.restarted);
}

/*!
 * @brief Stamp a connection's last frame, which times its next tickle
 *
 * @param[in,out] server  the server
 */
static void stamp_frame(struct afp_server *server)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    __atomic_store_n(&server->ring.last_frame, (int64_t) now.tv_sec,
                     __ATOMIC_RELEASE);
}

/*!
 * @brief Find the request the deadline's rule reads
 *
 * The caller holds the state lock.
 *
 * @param[in] server  the server
 * @returns the oldest OUT slot of a live connection, or NULL
 */
static struct dsi_slot *head_slot(struct afp_server *server)
{
    struct dsi_ring *ring = &server->ring;

    for (uint64_t turn = ring->head; turn != ring->tail; turn++) {
        struct dsi_slot *slot = &ring->slots[turn % DSI_RING_MAX];

        if (slot->state == DSI_SLOT_OUT
                && newer(slot->generation, ring->ended)) {
            return slot;
        }
    }

    return NULL;
}

/*!
 * @brief Move the ring's head past the slots the server is done with
 *
 * The caller holds the state lock.
 *
 * @param[in,out] server  the server
 */
static void move_head(struct afp_server *server)
{
    struct dsi_ring *ring = &server->ring;
    uint64_t from = ring->head;

    while (ring->head != ring->tail) {
        struct dsi_slot *slot = &ring->slots[ring->head % DSI_RING_MAX];

        if (slot->state == DSI_SLOT_OUT) {
            break;
        }

        slot->call = NULL;
        slot->state = DSI_SLOT_FREE;
        ring->head++;
    }

    if (ring->head != from) {
        pthread_cond_broadcast(&ring->place);
    }
}

/*!
 * @brief Link a post after the port's last, unless it is queued
 *
 * The caller holds the state lock, and on 1 broadcasts the port unlocked.
 *
 * @param[in,out] port  the port
 * @param[in,out] post  the post
 * @returns 1 when it linked the post, 0 for one already queued
 */
static int queue_post(struct dsi_port *port, struct dsi_post *post)
{
    if (post->queued) {
        return 0;
    }

    post->queued = 1;
    post->next = NULL;

    if (port->last) {
        port->last->next = post;
    } else {
        port->first = post;
    }

    port->last = post;
    port->posts++;
    return 1;
}

/*!
 * @brief End a call: its result, its waiter's wake, armed post and finish
 *
 * The caller holds the state lock, on 1 broadcasts the port unlocked, and then
 * runs the finishes linked (run_finishes()).
 *
 * @param[in,out] server    the server
 * @param[in,out] slot      the call's slot
 * @param[in,out] call      the call
 * @param[in]     result    the reply's result, or the failure that ended it
 * @param[in,out] finishes  the caller's list, which a call with a finish
 *                          joins
 * @returns 1 when it linked the call's armed post
 */
static int end_call(struct afp_server *server, struct dsi_slot *slot,
                    struct dsi_call *call, int result,
                    struct dsi_call **finishes)
{
    struct dsi_post *post = call->armed;
    call->result = result;
    call->done = 1;
    call->armed = NULL;

    if (call->finish) {
        call->finish_next = *finishes;
        *finishes = call;
    }

    afpc_point(AFPC_POINT_SLOT_WAKE, server);
    pthread_cond_broadcast(&slot->done);
    return post && queue_post(&server->port, post);
}

/*!
 * @brief Run the finishes of the calls an end linked, after the state lock
 *
 * @param[in] finishes  the list
 */
static void run_finishes(struct dsi_call *finishes)
{
    while (finishes) {
        struct dsi_call *next = finishes->finish_next;
        finishes->finish(finishes->owner);
        finishes = next;
    }
}

/*!
 * @brief Finish a request the server is done with
 *
 * The caller holds the state lock, on 1 broadcasts the port unlocked, and then
 * runs the finishes linked.
 *
 * @param[in,out] server    the server
 * @param[in,out] slot      the request's slot, OUT
 * @param[in]     result    the reply's result, or the failure that ended it
 * @param[in,out] finishes  the caller's list of calls with a finish
 * @returns 1 when it linked the call's armed post
 */
static int complete_slot(struct afp_server *server, struct dsi_slot *slot,
                         int result, struct dsi_call **finishes)
{
    int linked = 0;
    slot->state = DSI_SLOT_DONE;

    if (slot->call) {
        linked = end_call(server, slot, slot->call, result, finishes);
        slot->call = NULL;
    }

    move_head(server);
    return linked;
}

/*!
 * @brief Make a server's request ring and its port
 *
 * No other thread sees the server yet.
 *
 * @param[in,out] server  the server being set up
 */
void afpc_dsi_ring_init(struct afp_server *server)
{
    struct dsi_ring *ring = &server->ring;
    memset(ring, 0, sizeof(*ring));
    memset(&server->port, 0, sizeof(server->port));
    pthread_mutex_init(&ring->lock, NULL);
    pthread_cond_init(&ring->place, NULL);
    pthread_cond_init(&ring->state, NULL);
    pthread_cond_init(&server->port.posted, NULL);

    for (unsigned int i = 0; i < DSI_RING_MAX; i++) {
        pthread_cond_init(&ring->slots[i].done, NULL);
    }

    ring->length = DSI_RING_MAX;
    clock_gettime(CLOCK_MONOTONIC, &ring->restarted);
    ring->last_frame = (int64_t) ring->restarted.tv_sec;
    server->rx_match = -1;
}

/*!
 * @brief Free what afpc_dsi_ring_init() made
 *
 * No other thread uses the server.
 *
 * @param[in,out] server  the server being freed
 */
void afpc_dsi_ring_free(struct afp_server *server)
{
    struct dsi_ring *ring = &server->ring;

    for (unsigned int i = 0; i < DSI_RING_MAX; i++) {
        pthread_cond_destroy(&ring->slots[i].done);
    }

    pthread_cond_destroy(&server->port.posted);
    pthread_cond_destroy(&ring->state);
    pthread_cond_destroy(&ring->place);
    pthread_mutex_destroy(&ring->lock);
}

/*!
 * @brief Start a server's next connection generation
 *
 * The caller has ended the standing generation. Without a replay cache, the
 * request IDs restart with it, under the wire lock a sender holds to take one.
 *
 * @param[in,out] server  the server
 * @returns the new generation
 */
unsigned int afpc_dsi_next_generation(struct afp_server *server)
{
    unsigned int generation;
    pthread_mutex_lock(&server->send_mutex);
    generation = afp_server_next_connection_generation(server);
    pthread_mutex_lock(&server->ring.lock);

    if (!server->supports_replay_cache) {
        server->lastrequestid = 0;
    }

    pthread_mutex_unlock(&server->ring.lock);
    pthread_mutex_unlock(&server->send_mutex);
    return generation;
}

/*!
 * @brief Give the seconds an AFP request may lead its connection unanswered
 *
 * @param[in] command  the AFP command
 * @returns DSI_NO_LIMIT for afpd's disk work (FPCopyFile, FPSyncFork,
 *          FPFlushFork, FPMoveAndRename), else DSI_REPLY_WAIT
 */
unsigned short afpc_dsi_command_wait(unsigned char command)
{
    switch (command) {
    case afpCopyFile:
    case afpFlushFork:
    case afpMoveAndRename:
    case afpSyncFork:
        return DSI_NO_LIMIT;

    default:
        return DSI_REPLY_WAIT;
    }
}

/*!
 * @brief Take the session's next request ID
 *
 * The caller holds the wire lock, and the state lock the status text reads
 * the last ID under.
 *
 * @param[in,out] server  the server, whose last request ID advances
 * @returns the ID, in network byte order
 */
static uint16_t take_request_id(struct afp_server *server)
{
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

    return htons(server->lastrequestid);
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
 * frame under way keeps the session alive. A tickle restarts no reply clock.
 *
 * @param[in,out] server  server to tickle
 */
static void afpc_dsi_tickle_unless_busy(struct afp_server *server)
{
    struct dsi_header header;
    struct pollfd pfd;
    /* A tickle the busy wire skips counts as an attempt too. */
    stamp_frame(server);

    if (pthread_mutex_trylock(&server->send_mutex) != 0) {
        return;
    }

    /* A connect publishes its descriptor CONNECTING, before the session
     * opens: the state, read after the descriptor, keeps a tickle off it. */
    pfd.fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    pfd.events = POLLOUT;

    if (pfd.fd >= 0
            && __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
            == SERVER_STATE_CONNECTED
            && poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLOUT)) {
        struct dsi_frame frame = {
            .head = (char *) &header,
            .head_len = sizeof(header),
        };
        afpc_dsi_setup_header(server, &header, DSI_DSITickle);
        pthread_mutex_lock(&server->ring.lock);
        header.requestid = take_request_id(server);
        pthread_mutex_unlock(&server->ring.lock);
        (void) afpc_dsi_write_frame(server, pfd.fd, &frame, DSI_DSITickle,
                                    NULL);
    }

    pthread_mutex_unlock(&server->send_mutex);
}

/*!
 * @brief Tell an idle server the session is alive
 *
 * @param[in,out] server  server to tickle
 */
void afpc_dsi_sendtickle(struct afp_server *server)
{
    afpc_dsi_tickle_unless_busy(server);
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
                         sizeof(dsi_opensession_header), DSI_DSIOpenSession,
                         NULL);
}

/*!
 * @brief Whether a request went without the server's answer
 *
 * AFP's answers are kFPNoErr and -5000 down; anything else leaves open
 * whether the server acted.
 *
 * @param[in] rc  the request's result
 * @returns 1 for no answer, AFP_NEVER_LEFT included, 0 for an answer
 */
int afpc_dsi_unanswered(int rc)
{
    return rc != kFPNoErr && rc > kFPAccessDenied;
}

static _Thread_local const struct afp_server *tied_server;
static _Thread_local unsigned int tied_session;

/*!
 * @brief Tie the calling thread's next request to the session of a fork
 *
 * A new session reuses fork numbers: once a reconnect has started one, the
 * request does not leave (AFP_NEVER_LEFT).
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

#ifdef DSI_HOLD_NEEDS_ROOM
/*!
 * @brief A socket option's value
 *
 * @param[in] fd     the socket
 * @param[in] level  the option's level
 * @param[in] name   the option
 * @returns the value, or -1
 */
static int option_value(int fd, int level, int name)
{
    int value;
    socklen_t len = sizeof(value);
    return getsockopt(fd, level, name, &value, &len) == 0 ? value : -1;
}
#endif

/*!
 * @brief Whether a connection's frames of more than one piece hold their
 *        partial segments
 *
 * Under TCP_NOPUSH a blocking send waits for room of the low-water mark, so
 * a held tail, shorter than a segment, must leave that room in the buffer.
 *
 * @param[in] fd  the connected socket
 * @returns 1 where they hold, else 0
 */
int afpc_dsi_may_hold(int fd)
{
#ifdef DSI_HOLD_NEEDS_ROOM
    int buffer = option_value(fd, SOL_SOCKET, SO_SNDBUF);
    int lowat = option_value(fd, SOL_SOCKET, SO_SNDLOWAT);
    int mss = option_value(fd, IPPROTO_TCP, TCP_MAXSEG);
#ifdef __OpenBSD__
    /* OpenBSD sends segments of at most half the buffer */
    mss = mss < buffer / 2 ? mss : buffer / 2;
#endif
    return mss > 0 && lowat > 0 && buffer >= mss + lowat - 1;
#elif defined(DSI_HOLD)
    (void) fd;
    return 1;
#else
    (void) fd;
    return 0;
#endif
}

/*!
 * @brief Hold a frame's partial segments back, or end the hold
 *
 * A failed call changes only how the frame's bytes are packed.
 *
 * @param[in] fd  the connection
 * @param[in] on  1 to hold, 0 to end the hold
 */
static void hold_segments(int fd, int on)
{
#ifdef DSI_HOLD
    int value = on ? DSI_HOLDING : !DSI_HOLDING;
    (void) setsockopt(fd, IPPROTO_TCP, DSI_HOLD, &value, sizeof(value));
#else
    (void) fd;
    (void) on;
#endif
}

/*!
 * @brief Write one DSI frame to the server's socket
 *
 * The caller holds the wire lock: frames never interleave, and the
 * descriptor it loaded stays open until the frame ends.
 *
 * @param[in,out] server   server with a connected socket
 * @param[in]     fd       the descriptor loaded under the wire lock
 * @param[in]     frame    the frame's head, at any address, and data
 * @param[in]     command  the AFP command the frame carries, counted for
 *                         DSICommand and DSIWrite frames
 * @param[in]     turn     the frame's turn in the ring, or NULL for a tickle
 * @returns 0, or AFP_NEVER_LEFT when the frame did not leave whole
 */
static int afpc_dsi_write_frame(struct afp_server *server, int fd,
                                const struct dsi_frame *frame,
                                unsigned char command, const uint64_t *turn)
{
    /* The head may be unaligned, so its command is read as a byte. */
    unsigned char dsi_command =
        (unsigned char) frame->head[offsetof(struct dsi_header, command)];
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
    size_t total = frame->head_len + frame->data_len;
    int held = total > DSI_PIECE
               && __atomic_load_n(&server->hold_frames, __ATOMIC_RELAXED);
    /* Where the last piece starts, the pieces cut from the frame's start */
    size_t split = total - ((total - 1) % DSI_PIECE + 1); //NOSONAR c:S1854: read where ending the hold sends nothing

    if (held) {
        hold_segments(fd, 1);
    }

    while (msg.msg_iovlen > 0) {
        struct iovec piece[2];
        struct msghdr part = { .msg_iov = piece };
        struct afpc_frame_piece point = { .fd = fd };
        size_t room;

        if (!DSI_RELEASE_SENDS && held && sent >= split) {
            hold_segments(fd, 0);
            held = 0;
        }

        room = !DSI_RELEASE_SENDS && held ? split - sent : total - sent;
        room = min(room, DSI_SEND_DATA + (sent < frame->head_len
                                          ? frame->head_len - sent : 0));

        while (part.msg_iovlen < msg.msg_iovlen && room > 0) {
            piece[part.msg_iovlen] = msg.msg_iov[part.msg_iovlen];
            piece[part.msg_iovlen].iov_len =
                min(piece[part.msg_iovlen].iov_len, room);
            room -= piece[part.msg_iovlen].iov_len;
            point.len += piece[part.msg_iovlen].iov_len;
            part.msg_iovlen++;
        }

        afpc_point(AFPC_POINT_FRAME_PIECE, &point);
        /* A part on its own goes by send(): FreeBSD's sendmsg() allocates
         * in the kernel for the iovec it copies in. */
        ret = part.msg_iovlen == 1
              ? send(fd, piece[0].iov_base, piece[0].iov_len, MSG_NOSIGNAL)
              : sendmsg(fd, &part, MSG_NOSIGNAL);

        if (ret < 0) {
            int err = errno;

            if (err == EINTR) {
                continue;
            }

            /* A connection the server has closed ends when the loop reads
             * the close; the write only reports it. */
            if (err != EPIPE && err != EBADF) {
                perror("writing to server");
            }

            if (held) {
                hold_segments(fd, 0);
            }

            if (afpc_dsi_failed_send_ends_connection(sent, err)) {
                log_for_client(NULL, AFPFSD, LOG_ERR,
                               "dsi_send: ending the connection on fd=%d: a frame of DSI command %u failed with %zu of %zu bytes counted: %s (errno=%d)",
                               fd, dsi_command, sent, total, strerror(err),
                               err);
                shut_both_ways(fd);
            }

            return AFP_NEVER_LEFT;
        }

        sent += (size_t) ret;
        stamp_frame(server);

        if (turn) {
            pthread_mutex_lock(&server->ring.lock);

            if (head_slot(server)
                    == &server->ring.slots[*turn % DSI_RING_MAX]) {
                restart_clock(server);
            }

            pthread_mutex_unlock(&server->ring.lock);
        }

        afpc_msg_advance(&msg, (size_t) ret);
    }

    if (held) {
        hold_segments(fd, 0);
    }

    __atomic_add_fetch(&server->stats.tx_bytes, total, __ATOMIC_RELAXED);

    /* DSICommand frames carry AFP requests, and DSIWrite frames carry
     * writes. Status, session, and tickle exchanges are DSI's own. */
    if (dsi_command == DSI_DSICommand || dsi_command == DSI_DSIWrite) {
        server->stats.commands[command]++;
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

/* The refusals a fork's request waits out, beside AFP_NEVER_LEFT's final
 * ones: another thread's reconnect, or an end of its connection under way */
#define DSI_BESIDE_RECONNECT 1
#define DSI_AT_END 2

/* A send's bound, which moves only forward */
#define DSI_STAGE_FRESH 0
#define DSI_STAGE_END_WAITED 1
#define DSI_STAGE_SPENT 2

/*!
 * @brief Whether the ring has ended a connection generation
 *
 * Takes the state lock.
 *
 * @param[in,out] server      the server
 * @param[in]     generation  the generation
 * @returns 1 once the ring has failed and freed its requests, 0 before
 */
static int ring_ended(struct afp_server *server, unsigned int generation)
{
    int ended;
    pthread_mutex_lock(&server->ring.lock);
    ended = !newer(generation, server->ring.ended);
    pthread_mutex_unlock(&server->ring.lock);
    return ended;
}

/*!
 * @brief Make a session ready for a request, and set its frame's length
 *
 * No lock is held but the reconnect's own.
 *
 * @param[in]     server      server to send to
 * @param[in,out] frame       the request's head and data
 * @param[in,out] call        the caller's record, which receives the
 *                            refusal's reason, or NULL for no wait
 * @param[in]     flags       the send's DSI_SEND_* flags
 * @param[in,out] stage       the send's bound, spent by its own reconnect
 * @param[out]    generation  receives the current connection generation
 * @returns 0, -EINVAL for a server removed or never set up or a frame too
 *          long, DSI_BESIDE_RECONNECT or DSI_AT_END, else AFP_NEVER_LEFT
 */
static int prepare_send(struct afp_server *server,
                        const struct dsi_frame *frame, struct dsi_call *call,
                        unsigned char flags, int *stage,
                        unsigned int *generation)
{
    struct dsi_header header;
    unsigned int session;
    int state;
    int rc;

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

    if (loop_has_ended()) {
        return AFP_NEVER_LEFT;
    }

    if (afp_server_reconnects_elsewhere(server)) {
        return DSI_BESIDE_RECONNECT;
    }

    afpc_point(AFPC_POINT_SEND_FIRST_TEST, server);

    if (!call) {
        if (__atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
                == SERVER_STATE_DISCONNECTED
                || __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE) < 0) {
            return AFP_NEVER_LEFT;
        }

        *generation = afp_server_connection_generation(server);
        return 0;
    }

    afp_wait_for_started_loop();
    /* Before the state: a reconnect publishes its connection before it
     * moves the session. */
    session = afp_server_session_generation(server);
    state = __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE);
    afpc_point(AFPC_POINT_SEND_STATE, server);

    if (state == SERVER_STATE_DISCONNECTED) {
        char mesg[MAX_ERROR_LEN];
        unsigned int l = 0;

        if (afp_server_is_suspended(server)) {
            return AFP_NEVER_LEFT;
        }

        if (afp_server_reconnect_is_in_progress(server)) {
            return DSI_BESIDE_RECONNECT;
        }

        if ((flags & DSI_SEND_NO_RECONNECT) || *stage == DSI_STAGE_SPENT) {
            return AFP_NEVER_LEFT;
        }

        afpc_point(AFPC_POINT_SEND_RECONNECTS, server);
        memset(mesg, 0, sizeof(mesg));
        rc = afp_server_reconnect(server, mesg, &l, MAX_ERROR_LEN);

        if (rc == AFP_RECONNECT_ELSEWHERE) {
            return DSI_BESIDE_RECONNECT;
        }

        *stage = DSI_STAGE_SPENT;

        if (rc != 0) {
            if (mesg[0] != '\0') {
                log_for_client(NULL, AFPFSD, LOG_WARNING, "%s", mesg);
            } else {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Could not reconnect to %s",
                               server->server_name_printable);
            }

            if (rc == 1) {
                call->refusal = DSI_REFUSED_RECONNECT_FAILED;
            }

            return AFP_NEVER_LEFT;
        }

        /* A request may name the old session's volumes. */
        if (afp_server_session_generation(server) != session) {
            return AFP_NEVER_LEFT;
        }
    }

    *generation = afp_server_connection_generation(server);

    /* A generation the ring has not ended is a connect's, publishing. */
    if (__atomic_load_n(&server->fd, __ATOMIC_ACQUIRE) < 0) {
        return ring_ended(server, *generation) ? DSI_AT_END
               : DSI_BESIDE_RECONNECT;
    }

    return 0;
}

/*!
 * @brief Reserve a place in the ring for a request, waiting for one
 *
 * Only a reply, a place given back or the connection's end frees a place:
 * no timer. Takes the state lock alone.
 *
 * @param[in,out] server      the server
 * @param[in]     generation  the connection the request was made ready for
 * @returns 0 with a place reserved, or DSI_AT_END once that connection has
 *          ended
 */
static int reserve_place(struct afp_server *server, unsigned int generation)
{
    struct dsi_ring *ring = &server->ring;
    int waited = 0;
    int rc = 0;
    pthread_mutex_lock(&ring->lock);

    while (ring->tail - ring->head + ring->reserved >= ring->length
            && newer(generation, ring->ended)) {
        if (!waited) {
            ring->place_waits++;
            waited = 1;
        }

        afpc_point(AFPC_POINT_PLACE_WAIT, server);
        pthread_cond_wait(&ring->place, &ring->lock);
        ring->place_wakes++;
    }

    if (newer(generation, ring->ended)) {
        ring->reserved++;
    } else {
        rc = DSI_AT_END;
    }

    pthread_mutex_unlock(&ring->lock);
    return rc;
}

/*!
 * @brief Give a request its turn, its request ID and its slot, or refuse it
 *
 * The caller holds the wire lock and a reserved place. Takes the state lock.
 *
 * @param[in,out] server       the server
 * @param[in]     generation   the connection the request was made ready for
 * @param[in]     out          the request, whose head receives its ID
 * @param[in]     dsi_command  the frame's DSI command, which its reply repeats
 * @param[in,out] call         the caller's record, or NULL for no wait
 * @param[in]     tied         1 for a request tied to a fork's session
 * @param[in]     tie_session  that session's generation
 * @param[out]    turn         receives the request's turn
 * @param[out]    woke         set to 1 when the request restarted the clock
 *                             to a deadline the loop may sleep past
 * @returns 0, DSI_BESIDE_RECONNECT or DSI_AT_END, or AFP_NEVER_LEFT for
 *          another refusal
 */
static int fill_slot(struct afp_server *server, unsigned int generation,
                     const struct dsi_outgoing *out,
                     unsigned char dsi_command, struct dsi_call *call,
                     int tied, unsigned int tie_session, uint64_t *turn,
                     int *woke)
{
    struct dsi_ring *ring = &server->ring;
    struct dsi_slot *slot;
    uint16_t id;
    int new_head;
    int rc = 0;
    pthread_mutex_lock(&ring->lock);
    ring->reserved--;

    if (loop_has_ended()
            || (tied && tie_session != afp_server_session_generation(server))
            || ((out->flags & DSI_SEND_ASK_AHEAD)
                && (ring->ending || ring->suspended))) {
        rc = AFP_NEVER_LEFT;
    } else if (afp_server_reconnects_elsewhere(server)) {
        rc = DSI_BESIDE_RECONNECT;
    } else if (out->gate
               && __atomic_load_n(out->gate, __ATOMIC_ACQUIRE)
               != DSI_GATE_OPEN) {
        /* A reconnect closes every gate before the clear tested above. */
        rc = AFP_NEVER_LEFT;
    } else if (!newer(generation, ring->ended)
               || generation != afp_server_connection_generation(server)) {
        rc = DSI_AT_END;
    }

    if (rc != 0) {
        pthread_cond_broadcast(&ring->place);
        pthread_mutex_unlock(&ring->lock);
        return rc;
    }

    new_head = head_slot(server) == NULL;

    if (new_head) {
        restart_clock(server);
    }

    *turn = ring->tail++;
    slot = &ring->slots[*turn % DSI_RING_MAX];
    id = take_request_id(server);
    memcpy(out->head + offsetof(struct dsi_header, requestid), &id,
           sizeof(id));
    slot->turn = *turn;
    slot->requestid = ntohs(id);
    slot->command = out->command;
    slot->dsi_command = dsi_command;
    slot->wait = out->wait;
    slot->generation = generation;
    slot->call = call;

    if (call) {
        call->turn = *turn;
    }

    slot->state = DSI_SLOT_OUT;

    /* The loop sleeps at most DSI_TICKLE_WAIT past a CONNECTED connection's
     * last frame, to tickle it: a deadline no nearer needs no wake. */
    if (new_head) {
        unsigned int length = deadline_length(ring, generation, slot);
        *woke = length > 0
                && (length <= DSI_TICKLE_WAIT
                    || __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
                    != SERVER_STATE_CONNECTED);
    }

    pthread_mutex_unlock(&ring->lock);
    return 0;
}

/*!
 * @brief Wait once, counted, for the receive pass on a slot to end
 *
 * The pass's end broadcasts the slot only where a waiter is counted.
 *
 * @param[in,out] server  the server, its state lock held
 * @param[in,out] slot    the slot a pass receives on
 */
static void await_pass(struct afp_server *server, struct dsi_slot *slot)
{
    slot->pass_waiters++;
    afpc_point(AFPC_POINT_PASS_WAIT, server);
    pthread_cond_wait(&slot->done, &server->ring.lock);
    slot->pass_waiters--;
}

/*!
 * @brief Make one pass of a send: ready the session, fill a slot, write
 *
 * A failed write leaves its slot OUT, with no call, until the end frees it.
 * Takes the state lock alone, then the wire lock and the state lock inside it.
 *
 * @param[in]     server       server to send to
 * @param[in,out] call         the caller's record, set afresh, or NULL
 * @param[in]     out          the request
 * @param[in]     tied         1 for a request tied to a fork's session
 * @param[in]     tie_session  that session's generation
 * @param[in,out] stage        the send's bound
 * @param[out]    generation   receives the connection the pass went for
 * @returns 0 once the frame left whole, DSI_BESIDE_RECONNECT or DSI_AT_END,
 *          else AFP_NEVER_LEFT or -EINVAL
 */
static int send_once(struct afp_server *server, struct dsi_call *call,
                     const struct dsi_outgoing *out, int tied,
                     unsigned int tie_session, int *stage,
                     unsigned int *generation)
{
    const struct dsi_frame frame = {
        .head = out->head,
        .head_len = out->head_len,
        .data = out->data,
        .data_len = out->data_len,
    };
    /* The head may be unaligned. */
    unsigned char dsi_command =
        (unsigned char) out->head[offsetof(struct dsi_header, command)];
    uint64_t turn = 0;
    int woke = 0;
    int fd;
    int rc;

    if (call) {
        call->other = out->other;
        call->reply_handler = out->reply_handler;
        call->stream_buffer = out->stream_buffer;
        call->refusal = DSI_REFUSED_NONE;
        call->result = 0;
        call->done = 0;
        call->armed = NULL;
        call->finish = NULL;
        call->owner = NULL;
    }

    rc = prepare_send(server, &frame, call, out->flags, stage, generation);

    if (rc == 0) {
        rc = reserve_place(server, *generation);
    }

    if (rc != 0) {
        return rc;
    }

    afpc_point(AFPC_POINT_SEND_RESERVED, server);
    pthread_mutex_lock(&server->send_mutex);
    fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    rc = fill_slot(server, *generation, out, dsi_command, call, tied,
                   tie_session, &turn, &woke);

    /* The loop learns the new deadline before a long frame's write. */
    if (woke) {
        afpc_point(AFPC_POINT_SEND_WAKE, server);
        signal_main_thread();
    }

    if (rc == 0) {
        afpc_point(AFPC_POINT_SEND_FILLED, server);
    }

    if (rc == 0
            && afpc_dsi_write_frame(server, fd, &frame, out->command, &turn)
            != 0) {
        rc = DSI_AT_END;

        if (call) {
            struct dsi_slot *slot = &server->ring.slots[turn % DSI_RING_MAX];
            struct dsi_call *finishes = NULL;
            pthread_mutex_lock(&server->ring.lock);

            while (slot->call == call && slot->receiving) {
                await_pass(server, slot);
            }

            if (slot->call == call) {
                slot->call = NULL;
            }

            /* A call is armed only after its send returned 0: no post and
             * no finish. */
            (void) end_call(server, slot, call, AFP_NEVER_LEFT, &finishes);
            pthread_mutex_unlock(&server->ring.lock);
        }
    }

    /* Under the wire lock: each reserved pass reaches it in frame order. */
    afpc_point(AFPC_POINT_SEND_WRITTEN, server);
    pthread_mutex_unlock(&server->send_mutex);
    return rc;
}

/*!
 * @brief Send a request, waiting for a place in its connection's ring
 *
 * A fork's request without DSI_SEND_NO_RECONNECT waits out another thread's
 * reconnect and its connection's end, as its bound allows, then goes again.
 *
 * @param[in]     server  server to send to
 * @param[in,out] call    the caller's record, or NULL to send with no wait and
 *                        no reconnect
 * @param[in]     out     the request; the call sets its frame's length and ID
 * @returns 0 once the frame left whole, for the caller to wait on or give up;
 *          else AFP_NEVER_LEFT or -EINVAL, the record free, its reason set
 */
int afpc_dsi_call_send(struct afp_server *server, struct dsi_call *call,
                       const struct dsi_outgoing *out)
{
    int tied = tied_server != NULL && tied_server == server;
    unsigned int tie_session = tied_session;
    int waits = tied && call && !(out->flags & DSI_SEND_NO_RECONNECT);
    int stage = DSI_STAGE_FRESH;
    int rc;
    tied_server = NULL;

    for (;;) {
        unsigned int generation = 0;
        int outcome;
        rc = send_once(server, call, out, tied, tie_session, &stage,
                       &generation);

        if (rc <= 0 || !waits) {
            break;
        }

        /* An end met beside a reconnect under way is that reconnect's. */
        if (rc == DSI_AT_END && afp_server_reconnects_elsewhere(server)) {
            rc = DSI_BESIDE_RECONNECT;
        }

        if (stage == DSI_STAGE_SPENT
                || (rc == DSI_AT_END && stage == DSI_STAGE_END_WAITED)) {
            break;
        }

        outcome = afp_server_await_reconnect(server, rc == DSI_AT_END
                                             ? generation
                                             : AFP_AWAIT_BESIDE_RECONNECT);
        afpc_point(AFPC_POINT_SEND_HANDED, server);

        if (outcome == AFP_OUTCOME_FAILED) {
            call->refusal = DSI_REFUSED_RECONNECT_FAILED;
            break;
        }

        if (outcome == AFP_OUTCOME_CONNECTED) {
            stage = DSI_STAGE_SPENT;
        } else if (outcome == AFP_OUTCOME_END_WAITED) {
            stage = DSI_STAGE_END_WAITED;
        }
    }

    if (rc > 0) {
        rc = AFP_NEVER_LEFT;
    }

    if (rc != 0) {
        afpc_point(AFPC_POINT_SEND_REFUSED, call);
    }

    return rc;
}

/*!
 * @brief Wait for a sent request's result, with no timer
 *
 * Only for a call whose send returned 0 and that was not given up. A payload
 * past the buffer fails it with -EIO, a buffer whose hook gives none -ENOMEM.
 *
 * @param[in]     server  the server the call went to
 * @param[in,out] call    the call
 * @returns the reply's or its parser's result, -EIO once the connection ended,
 *          or ETIMEDOUT at the expiry or the CONNECTING give-up
 */
int afpc_dsi_call_wait(struct afp_server *server, struct dsi_call *call)
{
    struct dsi_ring *ring = &server->ring;
    int result;
    pthread_mutex_lock(&ring->lock);

    while (!call->done) {
        afpc_point(AFPC_POINT_CALL_WAIT, server);
        pthread_cond_wait(&ring->slots[call->turn % DSI_RING_MAX].done,
                          &ring->lock);
        ring->call_wakes++;
    }

    result = call->result;
    pthread_mutex_unlock(&ring->lock);
    return result;
}

/*!
 * @brief Test whether a sent request has its result, without waiting
 *
 * @param[in] server  the server the call went to
 * @param[in] call    the call
 * @returns 1 once the call's result is final, 0 before
 */
int afpc_dsi_call_done(struct afp_server *server, const struct dsi_call *call)
{
    int done;
    pthread_mutex_lock(&server->ring.lock);
    done = call->done;
    pthread_mutex_unlock(&server->ring.lock);
    return done;
}

/*!
 * @brief Give up a sent request: its reply then fills nothing
 *
 * Waits while a receive pass fills the call's storage. The slot stays until
 * the server is done with it.
 *
 * @param[in]     server  the server the call went to
 * @param[in,out] call    the call, whose storage is the caller's again once
 *                        the call returns
 */
void afpc_dsi_call_give_up(struct afp_server *server, struct dsi_call *call)
{
    struct dsi_ring *ring = &server->ring;
    struct dsi_slot *slot = &ring->slots[call->turn % DSI_RING_MAX];
    pthread_mutex_lock(&ring->lock);

    while (!call->done && slot->call == call && slot->turn == call->turn) {
        if (!slot->receiving) {
            slot->call = NULL;
            break;
        }

        await_pass(server, slot);
    }

    pthread_mutex_unlock(&ring->lock);
}

/*!
 * @brief Arm a finish on a call, run by the thread that ends the call
 *
 * The finish runs after the state lock, and owns the call's record, which it
 * frees.
 *
 * @param[in]     server  the server the call went to
 * @param[in,out] call    the call, whose send returned 0
 * @param[in]     finish  the owner's work at the call's end
 * @param[in]     owner   its argument
 * @returns 0 once armed or run, or -EAGAIN for a connection that is not
 *          connected, whose call its sender waits for
 */
int afpc_dsi_call_arm_finish(struct afp_server *server, struct dsi_call *call,
                             void (*finish)(void *owner), void *owner)
{
    int done;
    pthread_mutex_lock(&server->ring.lock);
    done = call->done;

    if (!done && __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_CONNECTED) {
        pthread_mutex_unlock(&server->ring.lock);
        return -EAGAIN;
    }

    if (!done) {
        call->finish = finish;
        call->owner = owner;
    }

    pthread_mutex_unlock(&server->ring.lock);

    if (done) {
        finish(owner);
    }

    return 0;
}

/*!
 * @brief Set a post up, unqueued, before its owner stores where it is
 *
 * @param[out] post    the post
 * @param[in]  number  the number the port's take gives
 */
void afpc_dsi_post_init(struct dsi_post *post, unsigned int number)
{
    post->next = NULL;
    post->queued = 0;
    post->number = number;
}

/*!
 * @brief Arm a post on a call, for its end to queue, or queue it if done
 *
 * Only the holder of the call's fork's send turn arms, as its last step.
 *
 * @param[in,out] server  the server the call went to
 * @param[in,out] post    the post
 * @param[in,out] call    the call, whose send returned 0
 */
void afpc_dsi_post_arm(struct afp_server *server, struct dsi_post *post,
                       struct dsi_call *call)
{
    int linked = 0;
    pthread_mutex_lock(&server->ring.lock);

    if (call->done) {
        linked = queue_post(&server->port, post);
    } else {
        call->armed = post;
    }

    pthread_mutex_unlock(&server->ring.lock);

    if (linked) {
        pthread_cond_broadcast(&server->port.posted);
    }
}

/*!
 * @brief Queue posts in one hold of the state lock, each unless queued
 *
 * @param[in,out] server  the server
 * @param[in]     posts   the posts, in the order they are linked
 * @param[in]     count   posts in posts
 */
void afpc_dsi_post_queue(struct afp_server *server,
                         struct dsi_post *const *posts, size_t count)
{
    int linked = 0;
    pthread_mutex_lock(&server->ring.lock);

    for (size_t i = 0; i < count; i++) {
        linked |= queue_post(&server->port, posts[i]);
    }

    pthread_mutex_unlock(&server->ring.lock);

    if (linked) {
        pthread_cond_broadcast(&server->port.posted);
    }
}

/*!
 * @brief Disarm a post and test which of its entry's calls are done
 *
 * The fork's send turn's taker calls it; then no call's end queues the post.
 *
 * @param[in,out] server   the server the calls went to
 * @param[in,out] post     the entry's post
 * @param[in,out] calls    the entry's calls on their way, at most 64
 * @param[in]     count    calls in calls
 * @param[out]    results  receives results[i], calls[i]'s result, where done
 * @returns bit i set where calls[i] is done
 */
uint64_t afpc_dsi_calls_done(struct afp_server *server, struct dsi_post *post,
                             struct dsi_call *const *calls, unsigned int count,
                             int *results)
{
    uint64_t done = 0;
    pthread_mutex_lock(&server->ring.lock);

    for (unsigned int i = 0; i < count; i++) {
        if (calls[i]->armed == post) {
            calls[i]->armed = NULL;
        }

        if (calls[i]->done) {
            done |= UINT64_C(1) << i;
            results[i] = calls[i]->result;
        }
    }

    pthread_mutex_unlock(&server->ring.lock);
    return done;
}

/*!
 * @brief Take the port's first post, waiting for one with no timer
 *
 * @param[in,out] server  the server
 * @returns the post's number, or -1 once the port is closed
 */
int afpc_dsi_port_take(struct afp_server *server)
{
    struct dsi_port *port = &server->port;
    struct dsi_post *post;
    pthread_mutex_lock(&server->ring.lock);

    while (!port->closed && !port->first) {
        afpc_point(AFPC_POINT_PORT_TAKE, server);
        pthread_cond_wait(&port->posted, &server->ring.lock);
    }

    if (port->closed) {
        pthread_mutex_unlock(&server->ring.lock);
        return -1;
    }

    post = port->first;
    port->first = post->next;

    if (!port->first) {
        port->last = NULL;
    }

    post->next = NULL;
    post->queued = 0;
    port->pops++;
    pthread_mutex_unlock(&server->ring.lock);
    return (int) post->number;
}

/*!
 * @brief Take every queued post whose number is in a range off the port
 *
 * Each counts as taken: the posts linked stay the posts taken plus queued.
 *
 * @param[in,out] server  the server
 * @param[in]     from    the range's first number
 * @param[in]     to      one past its last
 */
void afpc_dsi_port_drop(struct afp_server *server, unsigned int from,
                        unsigned int to)
{
    struct dsi_port *port = &server->port;
    struct dsi_post **link = &port->first;
    pthread_mutex_lock(&server->ring.lock);
    port->last = NULL;

    while (*link) {
        struct dsi_post *post = *link;

        if (post->number >= from && post->number < to) {
            *link = post->next;
            post->next = NULL;
            post->queued = 0;
            port->pops++;
        } else {
            port->last = post;
            link = &post->next;
        }
    }

    pthread_mutex_unlock(&server->ring.lock);
}

/*!
 * @brief Close the port: every take from then on returns -1
 *
 * @param[in,out] server  the server
 */
void afpc_dsi_port_close(struct afp_server *server)
{
    pthread_mutex_lock(&server->ring.lock);
    server->port.closed = 1;
    pthread_mutex_unlock(&server->ring.lock);
    pthread_cond_broadcast(&server->port.posted);
}

/*!
 * @brief Give the wait of a request the DSI layer's own sends put out
 *
 * @param[in] head     the frame's DSI header, at any address
 * @param[in] command  the AFP command, or the DSI command of DSI's own
 *                     exchanges
 * @returns afpc_dsi_command_wait()'s wait for a DSICommand or DSIWrite
 *          frame, DSI_REPLY_WAIT for DSI's own exchanges
 */
static unsigned short slot_wait(const char *head, unsigned char command)
{
    /* The head may be unaligned. */
    unsigned char dsi_command =
        (unsigned char) head[offsetof(struct dsi_header, command)];

    if (dsi_command == DSI_DSICommand || dsi_command == DSI_DSIWrite) {
        return afpc_dsi_command_wait(command);
    }

    return DSI_REPLY_WAIT;
}

/*!
 * @brief Send a request and wait for its result
 *
 * @param[in]     server         server to send to
 * @param[in,out] frame          the request's head and data
 * @param[in]     command        AFP command, or the DSI command of DSI's own
 *                               exchanges
 * @param[in,out] other          destination of the reply's contents
 * @param[in]     reply_handler  parser of the reply, or NULL for the
 *                               command's own
 * @param[in,out] stream_buffer  buffer that receives a read's data, or NULL
 *                               for other
 * @returns the server's result, or the send's failure: AFP_NEVER_LEFT or
 *          -EINVAL, or -EIO or ETIMEDOUT once sent
 */
static int send_waited(struct afp_server *server,
                       const struct dsi_frame *frame, unsigned char command,
                       void *other, afpc_dsi_reply_handler reply_handler,
                       struct afp_rx_buffer *stream_buffer)
{
    struct dsi_call call;
    const struct dsi_outgoing out = {
        .head = frame->head,
        .head_len = frame->head_len,
        .data = frame->data,
        .data_len = frame->data_len,
        .command = command,
        .wait = slot_wait(frame->head, command),
        .other = other,
        .reply_handler = reply_handler,
        .stream_buffer = stream_buffer,
    };
    int rc = afpc_dsi_call_send(server, &call, &out);

    if (rc != 0) {
        return rc;
    }

    return afpc_dsi_call_wait(server, &call);
}

/*!
 * @brief Send a request and wait for the reply its command's parser reads
 *
 * @param[in]     server      server to send to
 * @param[in,out] msg         request frame, DSI header first, whose length
 *                            and ID the call sets
 * @param[in]     size        bytes of msg
 * @param[in]     subcommand  AFP command, or the DSI command of DSI's own
 *                            exchanges
 * @param[in,out] other       destination of the reply's contents
 * @returns what send_waited() returns
 */
int afpc_dsi_send(struct afp_server *server, char *msg, int size,
                  unsigned char subcommand, void *other)
{
    const struct dsi_frame frame = { .head = msg, .head_len = (size_t) size };
    return send_waited(server, &frame, subcommand, other, NULL, NULL);
}

/*!
 * @brief Send a DSI request and wait for its reply
 *
 * @param[in]     server         server to send to
 * @param[in,out] msg            request frame, DSI header first, whose
 *                               length and ID the call sets
 * @param[in]     size           bytes of msg
 * @param[in]     subcommand     AFP command, or the DSI command of DSI's own
 *                               exchanges
 * @param[in,out] other          destination of the reply's contents
 * @param[in]     reply_handler  parser of the reply, or NULL for the
 *                               command's own
 * @param[in,out] stream_buffer  buffer that receives a read's data, or NULL
 *                               for other
 * @returns what send_waited() returns
 */
int afpc_dsi_send_with_reply(struct afp_server *server, char *msg, int size,
                             unsigned char subcommand, void *other,
                             afpc_dsi_reply_handler reply_handler,
                             struct afp_rx_buffer *stream_buffer)
{
    const struct dsi_frame frame = { .head = msg, .head_len = (size_t) size };
    return send_waited(server, &frame, subcommand, other, reply_handler,
                       stream_buffer);
}

/*!
 * @brief Send a DSI request and its data, and wait for its reply
 *
 * @param[in]     server      server to send to
 * @param[in,out] msg         the header and parameters, whose length field
 *                            the call sets to count the data too, and its ID
 * @param[in]     size        bytes of msg
 * @param[in]     data        the data, sent as they are
 * @param[in]     data_len    bytes of data
 * @param[in]     subcommand  the AFP command
 * @param[in,out] other       destination of the reply's contents
 * @returns what send_waited() returns
 */
int afpc_dsi_send_data(struct afp_server *server, char *msg, int size,
                       const char *data, size_t data_len,
                       unsigned char subcommand, void *other)
{
    const struct dsi_frame frame = {
        .head = msg,
        .head_len = (size_t) size,
        .data = data,
        .data_len = data_len,
    };
    return send_waited(server, &frame, subcommand, other, NULL, NULL);
}

/*!
 * @brief Send a DSI request without waiting for its reply
 *
 * It takes a slot, which its reply frees; a dropped connection refuses it.
 *
 * @param[in]     server      server to send to
 * @param[in,out] msg         request frame, DSI header first, whose length
 *                            and ID the call sets
 * @param[in]     size        bytes of msg
 * @param[in]     subcommand  the AFP command
 * @returns 0 once the frame left whole, else AFP_NEVER_LEFT or -EINVAL
 */
int afpc_dsi_send_no_reply(struct afp_server *server, char *msg, int size,
                           unsigned char subcommand)
{
    const struct dsi_outgoing out = {
        .head = msg,
        .head_len = (size_t) size,
        .command = subcommand,
        .wait = slot_wait(msg, subcommand),
    };
    return afpc_dsi_call_send(server, NULL, &out);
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
 * @param[in,out] server  server whose receive buffer holds the reply
 */
void afpc_dsi_opensession_reply(struct afp_server * server)
{
    const char *p;
    int offset;
    uint8_t option_type, option_len;
    unsigned int quantum = 0;
    unsigned int cache_size = 0;
    unsigned char cached = 0;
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

    pthread_mutex_lock(&server->ring.lock);
    server->ring.length = cache_size >= 1 ? min(cache_size, DSI_RING_MAX)
                          : DSI_RING_MAX;
    server->supports_replay_cache = cached;
    pthread_mutex_unlock(&server->ring.lock);

    if (quantum == 0 || quantum > DSI_MAX_QUANTUM) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Server quantum %u unusable, using %u",
                       quantum, DSI_DEFAULT_QUANTUM);
        quantum = DSI_DEFAULT_QUANTUM;
    }

    /* During a reconnect, other threads read the old quantum until this
     * assignment. */
    __atomic_store_n(&server->quantum, quantum, __ATOMIC_RELAXED);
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
 * @brief Take a shutdown notice: its line, then the session layer's upcall
 *
 * @param[in,out] server     the server
 * @param[in]     requestid  the notice's request ID, in network order
 * @param[in]     mins       the minutes it gives
 */
static void shutdown_notice(struct afp_server *server, uint16_t requestid,
                            unsigned char mins)
{
    log_for_client(NULL, AFPFSD, LOG_ERR,
                   "Got a shutdown notice in packet %d, going down in %d mins",
                   ntohs(requestid), mins);
    afp_server_shutdown_notice(server);
}

/*!
 * @brief Act on an attention the server sent, on a thread of its own
 *
 * A shutdown notice, flagged or in the server's message, sends writes through
 * and lands held bytes before the connection that carried it ends.
 *
 * @param[in] other  the attention's context, which the call frees with its
 *                   reference to the server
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

    if (shutdown) {
        shutdown_notice(server, packet->header.requestid, mins);
    }

    if (checkmessage) {
        afp_getsrvrmsg(server, AFPMESG_SERVER,
                       ((server->using_version && server->using_version->av_number >= 30) ? 1 : 0),
                       mesg);

        if (!shutdown
                && memcmp(mesg, "The server is going down for maintenance.",
                          41) == 0) {
            shutdown = 1;
            shutdown_notice(server, packet->header.requestid, mins);
        }
    }

    if (shutdown) {
        afpc_point(AFPC_POINT_NOTICE_END, server);
        loop_end_generation(server, context->connection_generation, -EIO);
    }

    afp_server_release(server);
    free(context);
    return NULL;
}


/*!
 * @brief Find the slot a reply's header answers, for every pass of the reply
 *
 * With afpd's in-order replies the match is the head. A reply of no slot is
 * not one this side sent on the connection: its payload is dropped.
 *
 * @param[in,out] server      server whose receive buffer holds the header,
 *                            and whose receive state keeps the slot's turn
 * @param[in]     generation  the reply's connection
 */
static void match_reply(struct afp_server *server, unsigned int generation)
{
    const struct dsi_header *header = (const void *) server->incoming_buffer;
    unsigned short id = ntohs(header->requestid);
    struct dsi_ring *ring = &server->ring;
    server->rx_match = 0;
    pthread_mutex_lock(&ring->lock);

    for (uint64_t turn = ring->head; turn != ring->tail; turn++) {
        const struct dsi_slot *slot = &ring->slots[turn % DSI_RING_MAX];

        if (slot->state == DSI_SLOT_OUT && slot->generation == generation
                && slot->requestid == id
                && slot->dsi_command == header->command) {
            server->rx_turn = turn;
            server->rx_match = 1;
            break;
        }
    }

    pthread_mutex_unlock(&ring->lock);

    if (server->rx_match == 0) {
        __atomic_add_fetch(&server->stats.runt_packets, 1, __ATOMIC_RELAXED);
        log_for_client(NULL, AFPFSD, LOG_INFO,
                       "Server '%s': a reply of ID %u answers no request; dropped",
                       server->server_name_printable, (unsigned int) id);
    }
}

/*!
 * @brief Hold the slot of the reply in progress for one receive pass
 *
 * While the slot is receiving, the pass alone touches its call's storage.
 *
 * @param[in,out] server      server whose receive state names the slot
 * @param[in]     generation  the reply's connection
 * @param[out]    call        receives the slot's call, NULL for one given up
 *                            or sent without a wait
 * @returns the slot, or NULL once the end or a completion has let the reply's
 *          request go
 */
static struct dsi_slot *hold_reply(struct afp_server *server,
                                   unsigned int generation,
                                   struct dsi_call **call)
{
    struct dsi_slot *slot =
            &server->ring.slots[server->rx_turn % DSI_RING_MAX];
    pthread_mutex_lock(&server->ring.lock);

    if (slot->state == DSI_SLOT_OUT && slot->turn == server->rx_turn
            && slot->generation == generation) {
        slot->receiving = 1;
        *call = slot->call;
    } else {
        slot = NULL;
    }

    pthread_mutex_unlock(&server->ring.lock);
    return slot;
}

/*!
 * @brief Let go of the slot a receive pass held
 *
 * The end leaves a receiving slot to this release, -EIO for a reply not yet
 * whole; the clock restarts for the pass's bytes before the waiter can wake.
 *
 * @param[in,out] server      the server
 * @param[in,out] slot        the slot hold_reply() gave
 * @param[in]     last        1 for the reply's last pass
 * @param[in]     result      the reply's result
 * @param[in,out] took_reply  1 where the pass took bytes of a reply, cleared
 *                            once the clock has restarted for them
 */
static void release_reply(struct afp_server *server, struct dsi_slot *slot,
                          int last, int result, int *took_reply)
{
    struct dsi_call *finishes = NULL;
    int linked = 0;
    pthread_mutex_lock(&server->ring.lock);
    slot->receiving = 0;

    if (*took_reply) {
        restart_clock(server);
        *took_reply = 0;
    }

    if (last) {
        linked = complete_slot(server, slot, result, &finishes);
    } else if (!newer(slot->generation, server->ring.ended)) {
        linked = complete_slot(server, slot, -EIO, &finishes);
    } else if (slot->pass_waiters > 0) {
        afpc_point(AFPC_POINT_SLOT_WAKE, server);
        pthread_cond_broadcast(&slot->done);
    }

    pthread_mutex_unlock(&server->ring.lock);

    if (linked) {
        pthread_cond_broadcast(&server->port.posted);
    }

    run_finishes(finishes);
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
 * The rest of a reply whose slot holds no call, or the end has freed, is
 * dropped. Every exit from a pass, an error's included, lets the slot go.
 *
 * @param[in,out] server      server whose stream to read
 * @param[in]     fd          the connection's descriptor
 * @param[in]     generation  the connection's generation
 * @param[out]    took_reply  set to 1 when the pass took bytes of a reply the
 *                            clock has not restarted for
 * @returns 0, or -1 for a stream that has ended or lost its framing
 */
static int afpc_dsi_recv_frame(struct afp_server *server, int fd,
                               unsigned int generation, int *took_reply)
{
    struct dsi_header * header = (void *) server->incoming_buffer;
    struct dsi_slot *slot = NULL;
    struct dsi_call *call = NULL;
    size_t amount_to_read = 0;
    ssize_t ret;
    int dropped = 0;
    /* The pass completes the reply's slot */
    int last = 0;
    int result = 0;
    int status = 0;
    size_t payload_length;
    size_t payload_read;
    size_t payload_remaining;

    /* The rest of a frame being dropped, one too long for the buffer or a
     * reply whose call has gone, is read a buffer's worth per call. */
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

        __atomic_add_fetch(&server->stats.rx_bytes, ret, __ATOMIC_RELAXED);
        server->discard_remaining -= ret;
        /* A reply's rx_match stays 0 or 1 until the next frame begins. */
        *took_reply = server->rx_match >= 0;
        return 0;
    }

    /* Make sure we have at least one  header */
    if ((size_t)server->data_read < sizeof(struct dsi_header)) {
        /* A frame's first byte starts its look-up afresh. */
        if (server->data_read == 0) {
            server->rx_match = -1;
        }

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
            int logged_out;
            pthread_mutex_lock(&server->ring.lock);
            /* After the client's half-close, the server's close between
             * frames is the logged-out session's end. */
            logged_out = server->ring.half_closed == generation
                         && server->data_read == 0;
            pthread_mutex_unlock(&server->ring.lock);
            log_for_client(NULL, AFPFSD, logged_out ? LOG_INFO : LOG_WARNING,
                           "dsi_recv: connection closed by server (EOF on fd=%d, data_read=%d/%zu)",
                           fd, server->data_read, sizeof(struct dsi_header));
            return -1;
        }

        __atomic_add_fetch(&server->stats.rx_bytes, ret, __ATOMIC_RELAXED);
        server->data_read += ret;
        *took_reply = header->flags == DSI_REPLY;

        /* Its payload mostly came with it, and that read never waits. */
        if (server->data_read == sizeof(struct dsi_header)) {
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

    payload_length = ntohl(header->length);
    payload_read = server->data_read - sizeof(struct dsi_header);

    /* Only a reply is looked up in the ring: a server's request carries the
     * server's own IDs, and a tickle's could equal a request's. */
    if (header->flags == DSI_REPLY) {
        if (server->rx_match < 0) {
            match_reply(server, generation);
        }

        if (server->rx_match > 0) {
            slot = hold_reply(server, generation, &call);
        }

        result = (int) ntohl(header->return_code.error_code);
        dropped = call == NULL;
    } else if (header->command != DSI_DSICloseSession
               && header->command != DSI_DSITickle
               && header->command != DSI_DSIAttention) {
        /* The server sends those three as requests and nothing else. */
        log_for_client(NULL, AFPFSD, LOG_INFO,
                       "Server '%s': DSI request of command %u, ID %u "
                       "dropped: not a request a server sends",
                       server->server_name_printable, header->command,
                       (unsigned int) ntohs(header->requestid));
        dropped = 1;
        __atomic_add_fetch(&server->stats.runt_packets, 1, __ATOMIC_RELAXED);
    }

    /* If it is a read, read in as much as we can */
    if (call &&
            ((slot->command == afpRead) ||
             (slot->command == afpReadExt))) {
        struct afp_rx_buffer *buf = call->stream_buffer
                                        ? call->stream_buffer
                                        : call->other;
        unsigned int announced = ntohl(header->length);
        unsigned int newmax;

        if ((server->data_read == sizeof(struct dsi_header))
                && (announced == 0)) {
            server->data_read = 0;
            last = 1;
            goto release;
        }

        if ((!buf) || (!buf->maxsize)) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "No buffer allocated for incoming data");
            status = -1;
            goto release;
        }

        /* The reply streams into the buffer across calls. A reply that
         * announces fewer bytes than the buffer holds, or more than it
         * can take, has put the stream out of step. */
        if (announced < buf->size || announced > buf->maxsize) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "dsi_recv: read reply of %u bytes, %u read into a buffer of %u",
                           announced, buf->size, buf->maxsize);
            status = -1;
            goto release;
        }

        newmax = buf->maxsize - buf->size;

        if (newmax > announced - buf->size) {
            newmax = announced - buf->size;
        }

#ifdef DEBUG_DSI
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "<<< read() in response to a request, %d bytes", newmax);
#endif

        if (!buf->data) {
            buf->data = buf->take(server, buf->take_arg);

            if (!buf->data) {
                result = -ENOMEM;
                goto drop;
            }
        }

        afpc_point(AFPC_POINT_READ_PASS, server);
        ret = afpc_dsi_read(server, fd, generation, buf->data + buf->size,
                            newmax);

        if (ret == DSI_READ_NONE) {
            goto release;
        }

        if (ret < 0) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "dsi_recv: read() error in afpRead response on fd=%d: %s (errno=%d)",
                           fd, strerror(errno), errno);
            status = -1;
            goto release;
        }

        if (ret == 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "dsi_recv: connection closed during afpRead response (EOF on fd=%d)",
                           fd);
            status = -1;
            goto release;
        }

        __atomic_add_fetch(&server->stats.rx_bytes, ret, __ATOMIC_RELAXED);
        *took_reply = 1;
        buf->size += ret;
        server->stream_read += ret;

        if (ntohl(header->length) != buf->size) {
            goto release;
        }

        server->stream_read = 0;

        /* The header's read takes no byte past the header. */
        if (server->data_read != sizeof(struct dsi_header)) {
            status = -1;
            goto release;
        }

        server->data_read = 0;
        last = 1;
        goto release;
    } else {
        /* Okay, so it isn't a response to an afpRead or afpReadExt */
        if (payload_length > (size_t)server->bufsize - sizeof(
                    struct dsi_header)) {
            /* No read asks for more than the quantum, so no frame longer
             * than both it and the buffer is one. */
            if (payload_length > server->quantum) {
                log_for_client(NULL, AFPFSD, LOG_ERR,
                               "dsi_recv: a DSI payload of %zu bytes is over the quantum of %u, id %d",
                               payload_length, server->quantum,
                               ntohs(header->requestid));
                status = -1;
                goto release;
            }

            if (dropped) {
                goto drop;
            }

            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "dsi_recv: dropping a DSI payload of %zu bytes over the receive buffer's %zu, id %d",
                           payload_length,
                           (size_t)server->bufsize - sizeof(struct dsi_header),
                           ntohs(header->requestid));
            result = -EIO;
            goto drop;
        }

        if (dropped) {
            goto drop;
        }

        if (payload_read > payload_length) {
            status = -1;
            goto release;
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
            goto release;
        }

        if (ret < 0) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "dsi_recv: read() error reading AFP packet on fd=%d: %s (errno=%d)",
                           fd, strerror(errno), errno);
            status = -1;
            goto release;
        }

        if (ret == 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "dsi_recv: connection closed while reading AFP packet (EOF on fd=%d)",
                           fd);
            status = -1;
            goto release;
        }

        __atomic_add_fetch(&server->stats.rx_bytes, ret, __ATOMIC_RELAXED);
        server->data_read += ret;
        *took_reply = header->flags == DSI_REPLY;

        if ((unsigned long) server->data_read < (ntohl(header->length) + sizeof(
                                                     *header))) {
            goto release;
        }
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
        if (call && result == 0) {
            afpc_dsi_opensession_reply(server);
        }

        break;

    case DSI_DSITickle:
        afpc_dsi_incoming_tickle(server);
        break;

    case DSI_DSIWrite:
    case DSI_DSICommand:
        if (call) {
            int reply_result;

            if (call->reply_handler) {
                reply_result = call->reply_handler(
                                   server, server->incoming_buffer,
                                   (unsigned int)server->data_read,
                                   call->other);
            } else {
                reply_result = afpc_dsi_command_reply(
                                   server, slot->command, call->other);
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
            status = -1;
            goto release;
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
        status = -1;
        goto release;
    }

    if ((unsigned long) server->data_read == ntohl(header->length) + sizeof(
                *header)) {
        /* The most common case */
        server->data_read = 0;
    } else {
        unsigned int packet_size = ntohl(header->length) + sizeof(*header);
        unsigned int size_to_copy;

        if ((unsigned int)server->data_read < packet_size) {
            status = -1;
            goto release;
        }

        size_to_copy = server->data_read - packet_size;
        memmove(server->incoming_buffer,
                server->incoming_buffer + packet_size,
                size_to_copy);
        server->data_read = size_to_copy;
    }

    last = 1;
    goto release;
drop:
    /* The payload taken so far is in a read's buffer or in this one. */
    server->discard_remaining = payload_length - payload_read
                                - server->stream_read;
    server->stream_read = 0;
    server->data_read = 0;
    last = 1;
release:

    if (slot) {
        release_reply(server, slot, last, result, took_reply);
    }

    return status;
}

/*!
 * @brief Read the next piece of a server's stream, as the loop thread does
 *
 * A connect or disconnect as the pass starts leaves it nothing to read.
 * Restarting the reply clock needs no signal on the loop's own thread.
 *
 * @param[in,out] server  server whose descriptor is ready
 * @returns 0, or -1 for a stream that has ended or lost its framing, or whose
 *          socket would hold back its next frame
 */
int afpc_dsi_recv(struct afp_server * server)
{
    unsigned int generation = afp_server_connection_generation(server);
    int fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    uint64_t before;
    int took_reply = 0;
    int ret;

    if (fd < 0 || afp_server_connection_generation(server) != generation) {
        return 0;
    }

    if (server->rx_generation != generation) {
        server->data_read = 0;
        server->discard_remaining = 0;
        server->stream_read = 0;
        server->rx_lowat = 1;
        server->rx_match = -1;
        server->rx_generation = generation;
    }

    before = server->stats.rx_bytes;
    ret = afpc_dsi_recv_frame(server, fd, generation, &took_reply);

    if (took_reply) {
        pthread_mutex_lock(&server->ring.lock);
        restart_clock(server);
        pthread_mutex_unlock(&server->ring.lock);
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

/*!
 * @brief Name a request's command, as the log lines and the status text do
 *
 * @param[in] slot  the request's slot
 * @returns the AFP command's name for a DSICommand or DSIWrite frame, else
 *          the DSI command's
 */
static const char *slot_command_name(const struct dsi_slot *slot)
{
    switch (slot->dsi_command) {
    case DSI_DSICommand:
    case DSI_DSIWrite:
        return afp_get_command_name(slot->command);

    case DSI_DSICloseSession:
        return "DSICloseSession";

    case DSI_DSIGetStatus:
        return "DSIGetStatus";

    case DSI_DSIOpenSession:
        return "DSIOpenSession";

    case DSI_DSITickle:
        return "DSITickle";

    case DSI_DSIAttention:
        return "DSIAttention";

    default:
        return "an undefined DSI command";
    }
}

/*!
 * @brief Give the length of a live connection's deadline
 *
 * The caller holds the state lock.
 *
 * @param[in] ring        the connection's ring
 * @param[in] generation  the connection, newer than the ring's ended
 * @param[in] head        the slot the deadline's rule reads, or NULL
 * @returns DSI_REPLY_WAIT for a half-closed connection, or with a head on a
 *          server marked ending; else the head's own wait; 0 for none
 */
static unsigned int deadline_length(const struct dsi_ring *ring,
                                    unsigned int generation,
                                    const struct dsi_slot *head)
{
    if (ring->half_closed == generation || (head && ring->ending)) {
        return DSI_REPLY_WAIT;
    }

    return head ? head->wait : 0U;
}

/*!
 * @brief Read what the loop's walk needs of a server's connection
 *
 * Takes the state lock.
 *
 * @param[in,out] server  the server
 * @param[out]    watch   receives the connection's state, head and deadline
 */
void afpc_dsi_watch(struct afp_server *server, struct dsi_watch *watch)
{
    struct dsi_ring *ring = &server->ring;
    const struct dsi_slot *slot;
    memset(watch, 0, sizeof(*watch));
    pthread_mutex_lock(&ring->lock);
    watch->generation = afp_server_connection_generation(server);
    watch->live = newer(watch->generation, ring->ended);
    watch->half_closed = watch->live && ring->half_closed == watch->generation;
    slot = head_slot(server);

    if (slot) {
        watch->head = 1;
        watch->turn = slot->turn;
        watch->called = slot->call != NULL;
        watch->requestid = slot->requestid;
        watch->command = slot->command;
    }

    if (watch->live) {
        watch->seconds = deadline_length(ring, watch->generation, slot);
    }

    if (watch->seconds > 0) {
        watch->due = 1;
        watch->deadline = ring->restarted;
        watch->deadline.tv_sec += watch->seconds;
    }

    pthread_mutex_unlock(&ring->lock);
    watch->last_frame = __atomic_load_n(&ring->last_frame, __ATOMIC_ACQUIRE);
}

/*!
 * @brief Give up the call of a connecting connection's silent head
 *
 * The slot stays until the server is done with it. Only on the loop's thread,
 * between its passes, where no slot is receiving. Takes the state lock.
 *
 * @param[in,out] server      the server
 * @param[in]     generation  the connection the walk read
 * @param[in]     turn        the turn of the head the walk read
 * @returns 1 when it gave the call up, 0 once the connection has ended or
 *          the slot holds no call of that turn
 */
int afpc_dsi_give_up_head(struct afp_server *server, unsigned int generation,
                          uint64_t turn)
{
    struct dsi_ring *ring = &server->ring;
    struct dsi_slot *slot = &ring->slots[turn % DSI_RING_MAX];
    struct dsi_call *finishes = NULL;
    const char *name = NULL;
    unsigned int id = 0;
    unsigned int seconds = 0;
    int linked = 0;
    pthread_mutex_lock(&ring->lock);

    if (newer(generation, ring->ended) && slot->state == DSI_SLOT_OUT
            && slot->turn == turn && slot->generation == generation
            && slot->call) {
        name = slot_command_name(slot);
        id = slot->requestid;
        seconds = deadline_length(ring, generation, slot);
        linked = end_call(server, slot, slot->call, ETIMEDOUT, &finishes);
        slot->call = NULL;
        restart_clock(server);
    }

    pthread_mutex_unlock(&ring->lock);

    if (linked) {
        pthread_cond_broadcast(&server->port.posted);
    }

    /* A connecting connection carries no call with a finish; none runs. */
    run_finishes(finishes);

    if (!name) {
        return 0;
    }

    log_for_client(NULL, AFPFSD, LOG_WARNING,
                   "Server '%s': request %u (%s) unanswered for %u s; the request is given up",
                   server->server_name_printable, id, name, seconds);
    return 1;
}

/*!
 * @brief End a connection generation's requests: the end's first step
 *
 * A receiving slot stays with its receiver. Waiters on the broadcasts test the
 * ended generation. Takes the state lock alone.
 *
 * @param[in,out] server      the server
 * @param[in]     generation  the generation that ends
 * @param[in]     error       its calls' result: -EIO, or ETIMEDOUT at the
 *                            expiry
 * @returns 1 when it ran, 0 when that generation had ended already
 */
int afpc_dsi_end_ring(struct afp_server *server, unsigned int generation,
                      int error)
{
    struct dsi_ring *ring = &server->ring;
    struct dsi_call *finishes = NULL;
    const struct dsi_slot *head;
    const char *name = NULL;
    unsigned int id = 0;
    unsigned int seconds;
    int half_closed;
    int linked = 0;
    pthread_mutex_lock(&ring->lock);

    if (!newer(generation, ring->ended)) {
        pthread_mutex_unlock(&ring->lock);
        return 0;
    }

    /* The expiry's line names the head, which the end frees. */
    head = head_slot(server);
    half_closed = ring->half_closed == generation;
    seconds = deadline_length(ring, generation, head);

    if (head) {
        name = slot_command_name(head);
        id = head->requestid;
    }

    ring->ended = generation;

    for (uint64_t turn = ring->head; turn != ring->tail; turn++) {
        struct dsi_slot *slot = &ring->slots[turn % DSI_RING_MAX];

        if (slot->state != DSI_SLOT_OUT || slot->receiving
                || newer(slot->generation, generation)) {
            continue;
        }

        if (slot->call) {
            linked |= end_call(server, slot, slot->call, error, &finishes);
            slot->call = NULL;
        }

        slot->state = DSI_SLOT_FREE;
    }

    move_head(server);
    pthread_cond_broadcast(&ring->place);
    pthread_cond_broadcast(&ring->state);
    pthread_mutex_unlock(&ring->lock);

    if (linked) {
        pthread_cond_broadcast(&server->port.posted);
    }

    run_finishes(finishes);

    if (error == ETIMEDOUT && half_closed) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Server '%s': the logged-out session did not end in %u s; the connection ends",
                       server->server_name_printable, seconds);
    } else if (error == ETIMEDOUT && name) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Server '%s': request %u (%s) unanswered for %u s; the connection ends",
                       server->server_name_printable, id, name, seconds);
    }

    return 1;
}

/*!
 * @brief Store the ending mark's name, waking the waits on its change
 *
 * @param[in,out] server   the server, its state lock held
 * @param[in]     name     the DSI_ENDING_* name
 * @param[in]     restart  1 to restart the reply clock
 */
static void name_ending(struct afp_server *server, unsigned char name,
                        int restart)
{
    __atomic_store_n(&server->ring.ending, name, __ATOMIC_RELEASE);

    if (restart) {
        restart_clock(server);
    }

    pthread_cond_broadcast(&server->ring.state);
}

/*!
 * @brief Take the ending mark from none for a session end or suspend
 *
 * Under the mark a request out, a no-limit one too, gets DSI_REPLY_WAIT, and
 * no reconnect runs. Takes the state lock.
 *
 * @param[in,out] server  the server
 * @param[in]     name    DSI_ENDING_UNMOUNT or DSI_ENDING_SUSPEND
 * @param[out]    found   receives the name the mark held
 * @returns 1 where it took the mark
 */
int afpc_dsi_take_ending(struct afp_server *server, unsigned char name,
                         unsigned char *found)
{
    int took;
    pthread_mutex_lock(&server->ring.lock);
    *found = server->ring.ending;
    took = *found == DSI_ENDING_NONE
           && !(name == DSI_ENDING_SUSPEND && server->ring.suspended);

    if (took) {
        name_ending(server, name, 1);
    }

    pthread_mutex_unlock(&server->ring.lock);
    signal_main_thread();
    return took;
}

/*!
 * @brief Give the ending mark the exit's name, over any other
 *
 * Takes the state lock.
 *
 * @param[in,out] server  the server
 */
void afpc_dsi_store_exit(struct afp_server *server)
{
    pthread_mutex_lock(&server->ring.lock);
    name_ending(server, DSI_ENDING_EXIT, 1);
    pthread_mutex_unlock(&server->ring.lock);
    signal_main_thread();
}

/*!
 * @brief Clear the ending mark where it holds a name
 *
 * The clock runs on from its last restart. Takes the state lock.
 *
 * @param[in,out] server  the server
 * @param[in]     name    the name the mark must hold
 * @returns 1 where it cleared it
 */
int afpc_dsi_clear_ending(struct afp_server *server, unsigned char name)
{
    int cleared;
    pthread_mutex_lock(&server->ring.lock);
    cleared = server->ring.ending == name;

    if (cleared) {
        name_ending(server, DSI_ENDING_NONE, 0);
    }

    pthread_mutex_unlock(&server->ring.lock);
    signal_main_thread();
    return cleared;
}

/*!
 * @brief End a suspend whose FPZzzzz was answered: the session sleeps
 *
 * The flag and the name's clear share one hold: a take finds one of them.
 * Takes the state lock.
 *
 * @param[in,out] server  the server
 */
void afpc_dsi_end_suspend(struct afp_server *server)
{
    pthread_mutex_lock(&server->ring.lock);
    __atomic_store_n(&server->ring.suspended, 1, __ATOMIC_RELEASE);

    if (server->ring.ending == DSI_ENDING_SUSPEND) {
        name_ending(server, DSI_ENDING_NONE, 0);
    }

    pthread_mutex_unlock(&server->ring.lock);
    signal_main_thread();
}

/*!
 * @brief Take the sleeping flag, as a resume does
 *
 * Takes the state lock.
 *
 * @param[in,out] server  the server
 * @returns 1 where the session slept, the flag then cleared
 */
int afpc_dsi_take_suspended(struct afp_server *server)
{
    int slept;
    pthread_mutex_lock(&server->ring.lock);
    slept = server->ring.suspended;
    __atomic_store_n(&server->ring.suspended, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&server->ring.lock);
    return slept;
}

/*!
 * @brief Store the sleeping flag back, where a resume did not connect
 *
 * Takes the state lock.
 *
 * @param[in,out] server  the server
 */
void afpc_dsi_store_suspended(struct afp_server *server)
{
    pthread_mutex_lock(&server->ring.lock);
    __atomic_store_n(&server->ring.suspended, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&server->ring.lock);
}

/*!
 * @brief Wait while the ending mark holds a suspend's name
 *
 * @param[in,out] server  the server
 */
void afpc_dsi_await_suspend_clear(struct afp_server *server)
{
    pthread_mutex_lock(&server->ring.lock);

    while (server->ring.ending == DSI_ENDING_SUSPEND) {
        afpc_point(AFPC_POINT_CLEAR_WAIT, server);
        pthread_cond_wait(&server->ring.state, &server->ring.lock);
    }

    pthread_mutex_unlock(&server->ring.lock);
}

/*!
 * @brief Whether a server's session end or suspend has begun
 *
 * @param[in] server  the server
 * @returns the ending mark's DSI_ENDING_* name, DSI_ENDING_NONE (0) for none
 */
int afpc_dsi_is_ending(struct afp_server *server)
{
    int ending;
    pthread_mutex_lock(&server->ring.lock);
    ending = server->ring.ending;
    pthread_mutex_unlock(&server->ring.lock);
    return ending;
}

/*!
 * @brief Shut a logged-out session's write side, and wait for its end
 *
 * The loop then reads and drops what comes until the server closes the
 * connection or the expiry ends it.
 *
 * @param[in,out] server  the server
 */
void afpc_dsi_half_close(struct afp_server *server)
{
    struct dsi_ring *ring = &server->ring;
    unsigned int generation;
    int fd;
    pthread_mutex_lock(&server->send_mutex);
    fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    generation = afp_server_connection_generation(server);

    if (fd >= 0) {
        /* Marked first: the server's close may come as the write side shuts. */
        pthread_mutex_lock(&ring->lock);
        ring->half_closed = generation;
        restart_clock(server);
        pthread_mutex_unlock(&ring->lock);
        shutdown(fd, SHUT_WR);
    }

    pthread_mutex_unlock(&server->send_mutex);
    signal_main_thread();

    if (fd < 0 || !loop_runs_elsewhere()) {
        return;
    }

    pthread_mutex_lock(&ring->lock);

    while (newer(generation, ring->ended)) {
        pthread_cond_wait(&ring->state, &ring->lock);
    }

    pthread_mutex_unlock(&ring->lock);
}

/* The requests out the status names before it counts the rest: a window's
 * asks, named whole, would crowd out the lines below them */
#define DSI_STATUS_NAMED 16U

/*!
 * @brief Write a server's request lines and counters for its status text
 *
 * Takes the state lock.
 *
 * @param[in]  server  the server
 * @param[out] text    receives the lines, cut to size - 1 bytes and terminated
 * @param[in]  size    bytes of text
 * @returns the bytes written, the terminator not counted
 */
int afpc_dsi_status(struct afp_server *server, char *text, size_t size)
{
    struct dsi_ring *ring = &server->ring;
    unsigned int out = 0;
    size_t pos = 0;
    int n;

    if (size == 0) {
        return 0;
    }

    pthread_mutex_lock(&ring->lock);
    n = snprintf(text, size, "    last request id: %u in queue: %" PRIu64 "\n",
                 (unsigned int) server->lastrequestid, ring->tail - ring->head);
    pos = min((size_t) max(n, 0), size - 1);

    for (uint64_t turn = ring->head; turn != ring->tail; turn++) {
        const struct dsi_slot *slot = &ring->slots[turn % DSI_RING_MAX];

        if (slot->state != DSI_SLOT_OUT || out++ >= DSI_STATUS_NAMED) {
            continue;
        }

        n = snprintf(text + pos, size - pos, "         request %u, %s\n",
                     (unsigned int) slot->requestid, slot_command_name(slot));
        pos = min(pos + (size_t) max(n, 0), size - 1);
    }

    if (out > DSI_STATUS_NAMED) {
        n = snprintf(text + pos, size - pos, "         and %u more\n",
                     out - DSI_STATUS_NAMED);
        pos = min(pos + (size_t) max(n, 0), size - 1);
    }

    n = snprintf(text + pos, size - pos,
                 "    waited for a place: %" PRIu64 "\n"
                 "    woken for a place: %" PRIu64 "\n"
                 "    woken for a reply: %" PRIu64 "\n"
                 "    posts to the deferred sender: %" PRIu64 "\n"
                 "    posts off the list: %" PRIu64 "\n",
                 ring->place_waits, ring->place_wakes, ring->call_wakes,
                 server->port.posts, server->port.pops);
    pos = min(pos + (size_t) max(n, 0), size - 1);
    pthread_mutex_unlock(&ring->lock);
    return (int) pos;
}
