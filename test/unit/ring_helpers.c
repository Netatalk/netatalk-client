/*
 * ring_helpers.c: the unit tests' calls on a server's request ring
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief The unit tests' calls on a server's request ring
 *
 * The ring_await_*() waits have no limit: the run's cap ends a case whose
 * count never comes. A wait that answers -1 gives up at the dead wait.
 */

#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "afp_fake_server.h"
#include "lib/afp_internal.h"
#include "lib/dsi_protocol.h"
#include "ring_helpers.h"

/*!
 * @brief Take a reply whose contents the test does not read
 *
 * @param[in] server   unused
 * @param[in] buffer   unused
 * @param[in] size     unused
 * @param[in] context  unused
 * @returns 0
 */
static int ignore_reply(struct afp_server *server, char *buffer,
                        unsigned int size, void *context)
{
    (void) server;
    (void) buffer;
    (void) size;
    (void) context;
    return 0;
}

/*!
 * @brief Pause between two looks at a count
 */
static void look_again(void)
{
    const struct timespec pause = { 0, 1000000L };
    nanosleep(&pause, NULL);
}

/*!
 * @brief Count the requests the server is not done with
 *
 * @param[in] server  the server
 * @returns the turns from the ring's head to its tail
 */
uint64_t ring_out(struct afp_server *server)
{
    uint64_t out;
    pthread_mutex_lock(&server->ring.lock);
    out = server->ring.tail - server->ring.head;
    pthread_mutex_unlock(&server->ring.lock);
    return out;
}

/*!
 * @brief Count the places of senders that hold no turn yet
 *
 * A sender held at the wire lock holds one.
 *
 * @param[in] server  the server
 * @returns the ring's reserved places
 */
unsigned int ring_reserved(struct afp_server *server)
{
    unsigned int reserved;
    pthread_mutex_lock(&server->ring.lock);
    reserved = server->ring.reserved;
    pthread_mutex_unlock(&server->ring.lock);
    return reserved;
}

/*!
 * @brief Count the sends that waited for a place
 *
 * @param[in] server  the server
 * @returns the ring's count of them
 */
uint64_t ring_place_waits(struct afp_server *server)
{
    uint64_t waits;
    pthread_mutex_lock(&server->ring.lock);
    waits = server->ring.place_waits;
    pthread_mutex_unlock(&server->ring.lock);
    return waits;
}

/*!
 * @brief Give the places the ring's full check counts
 *
 * @param[in] server  the server
 * @returns the ring's length
 */
unsigned int ring_length(struct afp_server *server)
{
    unsigned int length;
    pthread_mutex_lock(&server->ring.lock);
    length = server->ring.length;
    pthread_mutex_unlock(&server->ring.lock);
    return length;
}

/*!
 * @brief Read the time of the reply clock's last restart
 *
 * @param[in]  server     the server
 * @param[out] restarted  receives the CLOCK_MONOTONIC time
 */
void ring_restarted(struct afp_server *server, struct timespec *restarted)
{
    pthread_mutex_lock(&server->ring.lock);
    *restarted = server->ring.restarted;
    pthread_mutex_unlock(&server->ring.lock);
}

/*!
 * @brief Move a server's reply clock back, so its deadline falls due sooner
 *
 * @param[in,out] server   the server
 * @param[in]     seconds  how far back
 */
void ring_backdate(struct afp_server *server, unsigned int seconds)
{
    pthread_mutex_lock(&server->ring.lock);
    server->ring.restarted.tv_sec -= (time_t) seconds;
    pthread_mutex_unlock(&server->ring.lock);
}

/*!
 * @brief Give the turn a server's next request takes
 *
 * Turns never go back: two readings count the requests sent between them,
 * an end that frees their slots included.
 *
 * @param[in] server  the server
 * @returns the ring's tail
 */
uint64_t ring_tail(struct afp_server *server)
{
    uint64_t tail;
    pthread_mutex_lock(&server->ring.lock);
    tail = server->ring.tail;
    pthread_mutex_unlock(&server->ring.lock);
    return tail;
}

/*!
 * @brief Give the wait of the oldest request a server holds
 *
 * @param[in] server  the server
 * @returns the slot's wait in seconds, DSI_NO_LIMIT for none, or -1 with no
 *          request out
 */
int ring_lead_wait(struct afp_server *server)
{
    struct dsi_ring *ring = &server->ring;
    int wait = -1;
    pthread_mutex_lock(&ring->lock);

    for (uint64_t turn = ring->head; turn != ring->tail; turn++) {
        const struct dsi_slot *slot = &ring->slots[turn % DSI_RING_MAX];

        if (slot->state == DSI_SLOT_OUT) {
            wait = slot->wait;
            break;
        }
    }

    pthread_mutex_unlock(&ring->lock);
    return wait;
}

/*!
 * @brief Count the requests out whose slot still holds a call
 *
 * @param[in] server  the server
 * @returns the OUT slots from the ring's head to its tail that hold one
 */
unsigned int ring_called(struct afp_server *server)
{
    struct dsi_ring *ring = &server->ring;
    unsigned int called = 0;
    pthread_mutex_lock(&ring->lock);

    for (uint64_t turn = ring->head; turn != ring->tail; turn++) {
        const struct dsi_slot *slot = &ring->slots[turn % DSI_RING_MAX];
        called += slot->state == DSI_SLOT_OUT && slot->call != NULL;
    }

    pthread_mutex_unlock(&ring->lock);
    return called;
}

/*!
 * @brief Give the state of the slot a turn takes
 *
 * @param[in] server  the server
 * @param[in] turn    the turn
 * @returns DSI_SLOT_FREE, DSI_SLOT_OUT or DSI_SLOT_DONE
 */
int ring_slot_state(struct afp_server *server, uint64_t turn)
{
    int state;
    pthread_mutex_lock(&server->ring.lock);
    state = server->ring.slots[turn % DSI_RING_MAX].state;
    pthread_mutex_unlock(&server->ring.lock);
    return state;
}

/*!
 * @brief Whether the end has failed a connection's requests
 *
 * @param[in] server      the server
 * @param[in] generation  the connection's generation
 * @returns 1 once the ring's ended generation has reached it, across a wrap,
 *          0 before
 */
int ring_ended(struct afp_server *server, unsigned int generation)
{
    unsigned int ended;
    pthread_mutex_lock(&server->ring.lock);
    ended = server->ring.ended;
    pthread_mutex_unlock(&server->ring.lock);
    return (int)(ended - generation) >= 0;
}

/*!
 * @brief Whether the end has failed a server's current connection's requests
 *
 * @param[in] server  the server
 * @returns 1 once the ring has ended the current connection, 0 before
 */
int ring_ended_current(struct afp_server *server)
{
    return ring_ended(server, afp_server_connection_generation(server));
}

/*!
 * @brief Wait until the server is done with all but a number of requests
 *
 * @param[in] server  the server
 * @param[in] count   the requests still out to wait for
 */
void ring_await_out(struct afp_server *server, uint64_t count)
{
    while (ring_out(server) != count) {
        look_again();
    }
}

/*!
 * @brief Wait until a number of senders hold a place and no turn
 *
 * @param[in] server  the server
 * @param[in] count   the reserved places to wait for
 */
void ring_await_reserved(struct afp_server *server, unsigned int count)
{
    while (ring_reserved(server) < count) {
        look_again();
    }
}

/*!
 * @brief Wait until a number of sends have waited for a place
 *
 * @param[in] server  the server
 * @param[in] count   the waits to wait for
 */
void ring_await_place_waits(struct afp_server *server, uint64_t count)
{
    while (ring_place_waits(server) < count) {
        look_again();
    }
}

/*!
 * @brief Wait for a server's end to store DISCONNECTED
 *
 * The end stores it last: the next request reconnects only from there.
 *
 * @param[in] server  the server
 */
void ring_await_disconnected(struct afp_server *server)
{
    while (__atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_DISCONNECTED) {
        look_again();
    }
}

/*!
 * @brief Send a request of the test's own: an AFP command and a pad byte
 *
 * @param[in]     server   the server
 * @param[in,out] call     the request's record, or NULL to send with no wait
 * @param[in]     command  the AFP command
 * @param[in]     wait     the seconds it may lead its connection unanswered,
 *                         or DSI_NO_LIMIT
 * @param[in]     handler  its reply's parser, or NULL to ignore the reply
 * @param[in,out] other    what the parser receives, or a read's buffer
 * @returns afpc_dsi_call_send()'s result
 */
int ring_ask(struct afp_server *server, struct dsi_call *call,
             unsigned char command, unsigned short wait,
             afpc_dsi_reply_handler handler, void *other)
{
    return ring_ask_flags(server, call, command, wait, handler, other, 0);
}

/*!
 * @brief Send a request of the test's own with per-send flags
 *
 * @param[in]     server   the server
 * @param[in,out] call     the request's record, or NULL to send with no wait
 * @param[in]     command  the AFP command
 * @param[in]     wait     the seconds it may lead its connection unanswered,
 *                         or DSI_NO_LIMIT
 * @param[in]     handler  its reply's parser, or NULL to ignore the reply
 * @param[in,out] other    what the parser receives, or a read's buffer
 * @param[in]     flags    DSI_SEND_* flags
 * @returns afpc_dsi_call_send()'s result
 */
int ring_ask_flags(struct afp_server *server, struct dsi_call *call,
                   unsigned char command, unsigned short wait,
                   afpc_dsi_reply_handler handler, void *other,
                   unsigned char flags)
{
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
    } __attribute__((__packed__)) request;
    struct dsi_header header;
    struct dsi_outgoing out;
    afpc_dsi_setup_header(server, &header, DSI_DSICommand);
    memcpy(&request.header, &header, sizeof(header));
    request.command = command;
    request.pad = 0;
    memset(&out, 0, sizeof(out));
    out.head = (char *) &request;
    out.head_len = sizeof(request);
    out.command = command;
    out.wait = wait;
    out.reply_handler = handler ? handler : &ignore_reply;
    out.other = other;
    out.flags = flags;
    return afpc_dsi_call_send(server, call, &out);
}

/*!
 * @brief Hold the loop's thread in a reply's handler until the case lets go
 *
 * @param[in]     server  unused
 * @param[in]     buf     unused
 * @param[in]     size    unused
 * @param[in,out] other   the struct loop_hold
 * @returns 0
 */
int hold_the_loop(struct afp_server *server, char *buf, unsigned int size,
                  void *other)
{
    struct loop_hold *h = other;
    (void) server;
    (void) buf;
    (void) size;
    pthread_mutex_lock(&h->lock);
    h->entered = 1;
    pthread_cond_broadcast(&h->cond);

    while (!h->released) {
        pthread_cond_wait(&h->cond, &h->lock);
    }

    pthread_mutex_unlock(&h->lock);
    return 0;
}

/*!
 * @brief Wait until the loop runs a holding handler
 *
 * @param[in,out] h  the hold
 * @returns 0, or -1 at the dead wait
 */
int await_held_loop(struct loop_hold *h)
{
    struct timespec dead;
    int waited = 0;
    int entered;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&h->lock);

    while (!h->entered && waited == 0) {
        waited = pthread_cond_timedwait(&h->cond, &h->lock, &dead);
    }

    entered = h->entered;
    pthread_mutex_unlock(&h->lock);
    return entered ? 0 : -1;
}

/*!
 * @brief Let a holding handler return
 *
 * @param[in,out] h  the hold
 */
void release_loop(struct loop_hold *h)
{
    pthread_mutex_lock(&h->lock);
    h->released = 1;
    pthread_cond_broadcast(&h->cond);
    pthread_mutex_unlock(&h->lock);
}

/* The deferred sender's waits at its take, noted by the programs' points
 * inside the state lock; their lock is a leaf there */
static pthread_mutex_t take_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t take_cond = PTHREAD_COND_INITIALIZER;
static unsigned int takes;          /* the waits noted */
static unsigned int take_pops;      /* the port's pops at the last wait */
static const void *take_server;     /* its server, NULL once stopped */

/*!
 * @brief Note the deferred sender's wait at its take, at the port's take
 *        point, whose hold of the state lock covers the pops
 *
 * @param[in] server  the take's server
 */
void note_port_take(const struct afp_server *server)
{
    pthread_mutex_lock(&take_lock);
    takes++;
    take_pops = (unsigned int) server->port.pops;
    take_server = server;
    pthread_cond_broadcast(&take_cond);
    pthread_mutex_unlock(&take_lock);
}

/*!
 * @brief Note a deferred sender's stop, at the stop hook's point
 */
void note_sender_stop(void)
{
    pthread_mutex_lock(&take_lock);
    take_server = NULL;
    pthread_mutex_unlock(&take_lock);
}

/*!
 * @brief The port's pops at the deferred sender's last wait at its take
 *
 * @returns the pops
 */
unsigned int noted_take_pops(void)
{
    unsigned int pops;
    pthread_mutex_lock(&take_lock);
    pops = take_pops;
    pthread_mutex_unlock(&take_lock);
    return pops;
}

/*!
 * @brief Wait until the deferred sender waits at its take with every post
 *        taken
 *
 * @param[in] server  the deferred sender's server
 * @returns 0, or -1 at the dead wait
 */
int await_port(struct afp_server *server)
{
    struct timespec dead;
    int settled = 0;
    int waited = 0;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;

    while (!settled && waited == 0) {
        unsigned int seen;
        unsigned int pops;
        unsigned int posts;
        pthread_mutex_lock(&take_lock);
        seen = takes;
        pthread_mutex_unlock(&take_lock);
        pthread_mutex_lock(&server->ring.lock);
        pops = (unsigned int) server->port.pops;
        posts = (unsigned int) server->port.posts;
        pthread_mutex_unlock(&server->ring.lock);
        pthread_mutex_lock(&take_lock);
        settled = take_server == server && take_pops == pops && posts == pops;

        /* A take since the counts' read is read again, not waited for. */
        while (!settled && takes == seen && waited == 0) {
            waited = pthread_cond_timedwait(&take_cond, &take_lock, &dead);
        }

        pthread_mutex_unlock(&take_lock);
    }

    return settled ? 0 : -1;
}
