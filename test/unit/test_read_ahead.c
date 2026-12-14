/*
 *  test_read_ahead.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of the read-ahead ring's windows and a server's spare
 *        quanta
 */

#include <arpa/inet.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <utime.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/ahead.h"
#include "lib/client.h"
#include "lib/did.h"
#include "lib/forklist.h"
#include "lib/lowlevel.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "lib/resource.h"
#include "lib/rings.h"
#include "lib/utils.h"
#include "ring_helpers.h"
#include "tap.h"

#if defined(__SANITIZE_ADDRESS__)
#define TEST_POISON 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TEST_POISON 1
#endif
#endif

#ifdef TEST_POISON
#include <sanitizer/asan_interface.h>
#endif

/* A window's quantum, its fork's number and session, and its file */
#define QUANTUM (64U * 1024U)
#define FORK 42
#define SESSION 1U
static const struct afp_stamp opened = { 1000000000, 4096 };

/*!
 * @brief Swallow a log message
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

/* The points' counts and answer, under their lock */
static pthread_mutex_t points_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t points_cond = PTHREAD_COND_INITIALIZER;
static unsigned int maps;           /* quanta mapped */
static unsigned int unmaps;         /* quanta unmapped */
static unsigned int frees;          /* servers freed */
static const void *failing_ring;    /* the ring whose entries' makes fail */
static unsigned int failing_maps;   /* the next quanta's maps that fail */
static unsigned int takes;          /* the deferred sender's waits at its take */
static unsigned int sends;          /* places sent */
static unsigned int ring_locks;     /* read-ahead ring's locks taken */
static unsigned int openings;       /* openings that reached their hold */
static unsigned int end_stores;     /* live connections' ends stored */
static int holding_acts;            /* the deferred sender waits before acts */
/* The points count the quanta alone and take no lock, so a race case's
 * threads meet at no point; loaded relaxed, which orders nothing */
static int points_quiet;

/*! @brief A point that holds its next arrival, once it has let some by */
struct hold {
    int armed;
    enum afpc_point point;
    unsigned int passes;    /*!< the arrivals it lets by first */
    int holding;            /*!< whether the arrival it holds waits */
};

#define HOLDS 3U
static struct hold holds[HOLDS];
static unsigned int held;           /* arrivals held so far */
static unsigned int claim_waits;    /* readers' waits on a claimed place */
static unsigned int place_waits;    /* senders' waits for a ring's place */
static unsigned int call_waits;     /* waits on a sent call's result */
static unsigned int reconnect_waits; /* waits beside a reconnect or an end */
static unsigned int pass_waits;     /* give-ups' waits for a receive pass */
static unsigned int quantum_takes;  /* quanta taken */

/*!
 * @brief The program's test points
 *
 * A stop ends every hold of the deferred sender, so its join returns.
 *
 * @param[in] point   the point reached
 * @param[in] object  the point's object
 * @returns 1 for a make of the failing ring's entry, else 0
 */
static int test_points(enum afpc_point point, void *object)
{
    const struct hold *hold = NULL;
    int answer;
    __atomic_add_fetch(&maps, point == AFPC_POINT_QUANTUM_MAP,
                       __ATOMIC_RELAXED);
    __atomic_add_fetch(&unmaps, point == AFPC_POINT_QUANTUM_UNMAP,
                       __ATOMIC_RELAXED);

    if (__atomic_load_n(&points_quiet, __ATOMIC_RELAXED)) {
        return 0;
    }

    pthread_mutex_lock(&points_lock);
    frees += point == AFPC_POINT_SERVER_FREE;
    sends += point == AFPC_POINT_AHEAD_SEND;
    ring_locks += point == AFPC_POINT_RING_LOCK;
    openings += point == AFPC_POINT_AHEAD_OPEN;
    end_stores += point == AFPC_POINT_END_WOKE;
    claim_waits += point == AFPC_POINT_AHEAD_WAIT;
    place_waits += point == AFPC_POINT_PLACE_WAIT;
    call_waits += point == AFPC_POINT_CALL_WAIT;
    reconnect_waits += point == AFPC_POINT_AWAIT_WAIT;
    pass_waits += point == AFPC_POINT_PASS_WAIT;
    quantum_takes += point == AFPC_POINT_QUANTUM_TAKE;
    answer = point == AFPC_POINT_ENTRY_MAKE && object == failing_ring;

    /* A map that fails makes no quantum to unmap. */
    if (point == AFPC_POINT_QUANTUM_MAP && failing_maps > 0) {
        failing_maps--;
        __atomic_sub_fetch(&maps, 1, __ATOMIC_RELAXED);
        answer = 1;
    }

    if (point == AFPC_POINT_PORT_TAKE) {
        note_port_take(object);
        takes++;
    } else if (point == AFPC_POINT_SENDER_STOP) {
        note_sender_stop();
        holding_acts = 0;

        for (unsigned int i = 0; i < HOLDS; i++) {
            holds[i].holding = 0;
        }
    }

    for (unsigned int i = 0; i < HOLDS && !hold; i++) {
        if (holds[i].armed && holds[i].point == point
                && holds[i].passes-- == 0) {
            holds[i].armed = 0;
            holds[i].holding = 1;
            held++;
            hold = &holds[i];
        }
    }

    pthread_cond_broadcast(&points_cond);

    while ((point == AFPC_POINT_PORT_ACT && holding_acts)
            || (hold && hold->holding)) {
        pthread_cond_wait(&points_cond, &points_lock);
    }

    pthread_mutex_unlock(&points_lock);
    return answer;
}

/*!
 * @brief Hold the deferred sender before each act, or let it go
 *
 * @param[in] on  1 to hold, 0 to let go
 */
static void hold_acts(int on)
{
    pthread_mutex_lock(&points_lock);
    holding_acts = on;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Hold a point's next arrival, after the arrivals it lets by
 *
 * @param[in] slot    the hold, below HOLDS
 * @param[in] point   the point
 * @param[in] passes  the arrivals let by first
 * @returns the count of arrivals held once that one waits
 */
static unsigned int hold_at(unsigned int slot, enum afpc_point point,
                            unsigned int passes)
{
    unsigned int target;
    pthread_mutex_lock(&points_lock);
    holds[slot].point = point;
    holds[slot].passes = passes;
    holds[slot].armed = 1;
    target = held + 1;
    pthread_mutex_unlock(&points_lock);
    return target;
}

/*!
 * @brief Let the arrival a hold holds go, and with off the hold not yet met
 *
 * @param[in] slot  the hold
 * @param[in] off   1 to disarm the hold too
 */
static void let_go_held(unsigned int slot, int off)
{
    pthread_mutex_lock(&points_lock);
    holds[slot].armed = holds[slot].armed && !off;
    holds[slot].holding = 0;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Have the makes of a ring's entries fail, or none
 *
 * @param[in] ring  the ring, or NULL
 */
static void fail_makes(const void *ring)
{
    pthread_mutex_lock(&points_lock);
    failing_ring = ring;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief A count of the points
 *
 * @param[in] counter  maps or unmaps
 * @returns its value
 */
static unsigned int tally(const unsigned int *counter)
{
    unsigned int n;
    pthread_mutex_lock(&points_lock);
    n = __atomic_load_n(counter, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&points_lock);
    return n;
}

/*!
 * @brief Release a case's server and, once it is freed, check that every
 *        quantum mapped has been unmapped
 *
 * Called once the case's steps have passed: a failed step can leave a ring
 * its free cannot walk.
 *
 * @param[in,out] server  the server, the case's reference its last
 * @returns 0, or -1 where a quantum stays mapped or the free never comes
 */
static int release_level(struct afp_server *server)
{
    struct timespec dead;
    unsigned int before;
    int waited = 0;
    int level;
    pthread_mutex_lock(&points_lock);
    before = frees;
    pthread_mutex_unlock(&points_lock);
    afp_server_release(server);
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (frees == before && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    level = frees != before && __atomic_load_n(&maps, __ATOMIC_RELAXED)
            == __atomic_load_n(&unmaps, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&points_lock);
    return level ? 0 : -1;
}

/*!
 * @brief A server whose rings serve a mount of a readahead
 *
 * @param[in] readahead  the mount's readahead
 * @returns the server, or NULL without memory
 */
static struct afp_server *mount_server(unsigned int readahead)
{
    struct afp_server *server = afp_server_init(NULL);

    if (server) {
        server->quantum = QUANTUM;
        rings_set_counts(server, readahead, 1);
    }

    return server;
}

/*!
 * @brief Take a window of the file every case opens
 *
 * @param[in,out] server  the server
 * @param[in]     cnid    the fork's node ID
 * @returns the window, or NULL
 */
static struct afp_window *take_window(struct afp_server *server,
                                      uint32_t cnid)
{
    return rings_window_take(server, cnid, &opened, FORK, SESSION);
}

/*!
 * @brief Whether each of a window's places takes a quantum through its hook,
 *        each given back
 *
 * @param[in,out] server  the window's server
 * @param[in]     w       the window
 * @returns 0, or -1 where a place has no hook or its hook gives nothing
 */
static int places_take_through_their_hook(struct afp_server *server,
                                          struct afp_window *w)
{
    for (unsigned int i = 0; i < server->spares.readahead; i++) {
        struct afp_rx_buffer *rx = &w->places[i].rx;
        struct afp_spare spare = { NULL, QUANTUM };

        if (rx->take && rx->take_arg == w) {
            spare.quantum = rx->take(server, rx->take_arg);
        }

        if (!spare.quantum) {
            return -1;
        }

        rings_quanta_free(&spare, rings_quanta_give(server, &spare, 1));
    }

    return 0;
}

/*!
 * @brief A window's make that fails gives no window and leaves the ring as it
 *        was; the next take makes the window, open, its places' hooks set
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_make_gives_no_window(void)
{
    struct afp_server *server = mount_server(16);
    const struct afp_ahead_ring *ring;
    const struct afp_window *failed;
    struct afp_window *w;
    int ret = 0;

    if (!server) {
        return 1;
    }

    ring = &server->ahead_ring;
    fail_makes(ring);
    failed = take_window(server, 7);
    fail_makes(NULL);

    if (failed) {
        ret = 2;
    } else if (ring->made != 0 || rings_windows_taken(server) != 0) {
        ret = 3;
    } else {
        w = take_window(server, 7);

        if (!w || w->number != 0 || w->post.number != 0 || ring->made != 1
                || rings_windows_taken(server) != 1 || ring->keys[0] != 7) {
            ret = 4;
        } else if (w->gate != DSI_GATE_OPEN || w->quantum != QUANTUM
                   || w->forkid != FORK || w->session != SESSION
                   || w->stamp.mod_ns != opened.mod_ns
                   || w->stamp.size != opened.size) {
            ret = 5;
        } else if (places_take_through_their_hook(server, w) != 0) {
            ret = 6;
        }
    }

    if (ret == 0 && release_level(server) != 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A window given back is the next opener's, the lowest free number,
 *        with no entry made for it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_given_back_is_taken_again(void)
{
    struct afp_server *server = mount_server(16);
    const struct afp_ahead_ring *ring;
    struct afp_window *first;
    const struct afp_window *second;
    int ret = 0;

    if (!server) {
        return 1;
    }

    ring = &server->ahead_ring;
    first = take_window(server, 7);
    second = take_window(server, 8);

    if (!first || !second || first->number != 0 || second->number != 1) {
        ret = 2;
    } else {
        rings_window_give(server, first);

        if (take_window(server, 9) != first || ring->made != 2
                || ring->keys[0] != 9 || rings_windows_taken(server) != 2) {
            ret = 3;
        }
    }

    if (ret == 0 && release_level(server) != 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief With every window of the read-ahead ring taken, the next take gives
 *        none
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_full_ring_gives_no_window(void)
{
    struct afp_server *server = mount_server(1);
    unsigned int taken = 0;
    int ret = 0;

    if (!server) {
        return 1;
    }

    while (taken < AFP_RING_ENTRIES && take_window(server, taken + 2)) {
        taken++;
    }

    if (taken != AFP_RING_ENTRIES) {
        ret = 2;
    } else if (take_window(server, 500)) {
        ret = 3;
    } else if (rings_windows_taken(server) != AFP_RING_ENTRIES
               || server->ahead_ring.made != AFP_RING_ENTRIES) {
        ret = 4;
    }

    if (ret == 0 && release_level(server) != 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A reply's values with no node ID close no window and write no stamp
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_values_with_no_node_id_close_no_window(void)
{
    const struct afp_stamp other = { opened.mod_ns + 1, opened.size + 1 };
    struct afp_server *server = mount_server(16);
    uint64_t closed[AFP_WINDOW_SET_WORDS] = { 0 };
    const struct afp_window *w;
    int ret = 0;

    if (!server) {
        return 1;
    }

    w = take_window(server, 7);

    if (!w) {
        ret = 2;
    } else {
        rings_close_file(server, 0, &other, 0, closed);

        if (!rings_window_open(w) || closed[0] != 0 || closed[1] != 0
                || w->stamp.mod_ns != opened.mod_ns
                || w->stamp.size != opened.size) {
            ret = 3;
        }
    }

    if (ret == 0 && release_level(server) != 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A quantum given back is the next take's, with no map, and past the
 *        cap the list leaves a quantum to its giver
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_spares_are_kept_to_the_cap(void)
{
    struct afp_server *server = mount_server(2);
    struct afp_spare quanta[3];
    unsigned int mapped = tally(&maps);
    unsigned int left;
    int ret = 0;

    if (!server) {
        return 1;
    }

    for (unsigned int i = 0; i < 3; i++) {
        quanta[i].quantum = rings_quantum_take(server, QUANTUM);
        quanta[i].size = QUANTUM;
    }

    if (!quanta[0].quantum || !quanta[1].quantum || !quanta[2].quantum) {
        return 2;
    }

    left = rings_quanta_give(server, quanta, 3);

    if (left != 1 || tally(&maps) - mapped != 3) {
        ret = 3;
    } else {
        struct afp_spare again = { NULL, QUANTUM };
        again.quantum = rings_quantum_take(server, QUANTUM);

        if (again.quantum != quanta[1].quantum
                || tally(&maps) - mapped != 3) {
            ret = 4;
        }

        if (again.quantum) {
            rings_quanta_free(&again, rings_quanta_give(server, &again, 1));
        }
    }

    rings_quanta_free(quanta, left);

    if (ret == 0 && release_level(server) != 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A take that meets a spare of another size unmaps it and maps one of
 *        its own size
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_spare_of_an_old_size_is_freed_at_the_take(void)
{
    struct afp_server *server = mount_server(2);
    struct afp_spare old = { NULL, QUANTUM };
    struct afp_spare now = { NULL, 2 * QUANTUM };
    unsigned int mapped;
    unsigned int unmapped;
    int ret = 0;

    if (!server) {
        return 1;
    }

    old.quantum = rings_quantum_take(server, old.size);

    if (!old.quantum || rings_quanta_give(server, &old, 1) != 0) {
        ret = 2;
    } else {
        mapped = tally(&maps);
        unmapped = tally(&unmaps);
        now.quantum = rings_quantum_take(server, now.size);

        if (!now.quantum || tally(&maps) - mapped != 1
                || tally(&unmaps) - unmapped != 1) {
            ret = 3;
        } else {
            rings_quanta_free(&now, rings_quanta_give(server, &now, 1));
        }
    }

    if (ret == 0 && release_level(server) != 0) {
        ret = 4;
    }

    return ret;
}

#ifdef TEST_POISON
/*!
 * @brief A spare reads poisoned through its whole length, and the quantum a
 *        take hands out does not
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_spare_is_poisoned_whole(void)
{
    struct afp_server *server = mount_server(1);
    struct afp_spare spare = { NULL, QUANTUM };
    char *q;
    int ret = 0;

    if (!server) {
        return 1;
    }

    q = rings_quantum_take(server, QUANTUM);
    spare.quantum = q;

    if (!q || rings_quanta_give(server, &spare, 1) != 0) {
        ret = 2;
    } else if (!__asan_address_is_poisoned(q)
               || !__asan_address_is_poisoned(q + 15)
               || !__asan_address_is_poisoned(q + QUANTUM - 1)) {
        ret = 3;
    } else if (rings_quantum_take(server, QUANTUM) != q) {
        ret = 4;
    } else if (__asan_region_is_poisoned(q, QUANTUM) != NULL) {
        ret = 5;
    } else {
        rings_quanta_free(&spare, rings_quanta_give(server, &spare, 1));
    }

    if (ret == 0 && release_level(server) != 0) {
        ret = 6;
    }

    return ret;
}
#endif

/* The file a read session's fake server holds: its node ID and its date */
#define FILE_CNID 77U
#define FILE_DATE 1000U

/*!
 * @brief A count of the points, read under their lock
 *
 * @param[in] counter  the count
 * @returns its value
 */
static unsigned int counted(const unsigned int *counter)
{
    return tally(counter);
}

/*!
 * @brief Wait until a count of the points reaches a value
 *
 * @param[in] counter  a count written under the points' lock
 * @param[in] count    the value
 * @returns 0 once it has, -1 at the dead wait
 */
static int await_count(const unsigned int *counter, unsigned int count)
{
    struct timespec dead;
    int waited = 0;
    int ret;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (*counter < count && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    ret = *counter >= count ? 0 : -1;
    pthread_mutex_unlock(&points_lock);
    return ret;
}

/*!
 * @brief Start a socketpair session on a Netatalk fake server whose file
 *        holds each offset's byte, with a mount's counts
 *
 * @param[out] fake         the fake server
 * @param[in]  readahead    the mount's readahead
 * @param[in]  writebehind  its writebehind
 * @param[in]  prefetch     its prefetch
 * @param[in]  length       the file's length
 * @returns 0, or -1 where the session or its deferred sender is not made
 */
static int start_session(struct afp_fake_server *fake, unsigned int readahead,
                         unsigned int writebehind, unsigned int prefetch,
                         uint32_t length)
{
    memset(fake, 0, sizeof(*fake));
    fake->read_file = 1;
    fake->read_pattern = 1;
    fake->file_params = 1;
    fake->data_length = length;
    fake->params_cnid = FILE_CNID;
    fake->params_date = htonl(FILE_DATE);

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    fake->server->quantum = QUANTUM;
    fake->server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake->volume.mapping = AFP_MAPPING_COMMON;
    return ml_start_deferred_sender(&fake->volume, readahead, writebehind,
                                    prefetch);
}

/*!
 * @brief start_session() for a mount that writes nothing behind
 *
 * @param[out] fake       the fake server
 * @param[in]  readahead  the mount's readahead
 * @param[in]  prefetch   its prefetch
 * @param[in]  length     the file's length
 * @returns start_session()'s answer
 */
static int start_reading(struct afp_fake_server *fake, unsigned int readahead,
                         unsigned int prefetch, uint32_t length)
{
    return start_session(fake, readahead, 0, prefetch, length);
}

/*!
 * @brief Wait until the deferred sender waits at its take with every post
 *        taken, then until the server has recorded every request
 *
 * @param[in] server  the session's server
 * @returns 0, or -1 at the dead wait or where the barrier fails
 */
static int settle_server(struct afp_server *server)
{
    return await_port(server) == 0
           && afp_getsrvrmsg(server, AFPMESG_LOGIN, 1, NULL) == 0 ? 0 : -1;
}

/*!
 * @brief settle_server() for a socketpair session
 *
 * @param[in,out] fake  the fake server
 * @returns settle_server()'s answer
 */
static int settle(struct afp_fake_server *fake)
{
    return settle_server(fake->server);
}

/*!
 * @brief The FPReadExt requests the fake server recorded at an offset
 *
 * @param[in] fake    the fake server
 * @param[in] offset  the offset
 * @returns the count, or UINT_MAX once its record of commands has filled
 */
static unsigned int asked_at(struct afp_fake_server *fake, uint64_t offset)
{
    unsigned int count = 0;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        uint64_t at;
        memcpy(&at, fake->requests[i] + 4, sizeof(at));
        count += fake->commands[i] == afpReadExt && ntoh64(at) == offset;
    }

    if (fake->ncommands >= sizeof(fake->commands)) {
        count = UINT_MAX;
    }

    pthread_mutex_unlock(&fake->lock);
    return count;
}

/*!
 * @brief Hold the fake server's next request of a command aside until the
 *        next release
 *
 * @param[in,out] fake     the fake server
 * @param[in]     command  the command
 */
static void hold_aside(struct afp_fake_server *fake, uint8_t command)
{
    pthread_mutex_lock(&fake->hold_mutex);
    fake->hold = command;
    fake->hold_aside = 1;
    fake->held = 0;
    fake->released = 0;
    pthread_mutex_unlock(&fake->hold_mutex);
}

/*!
 * @brief The FPReadExt requests the fake server recorded, the furthest end
 *        of any and the most bytes one asked
 *
 * @param[in]  fake  the fake server
 * @param[out] upto  receives the furthest end
 * @param[out] most  receives the most bytes one asked
 * @returns the count, or UINT_MAX once its record of commands has filled
 */
static unsigned int read_asks(struct afp_fake_server *fake, uint64_t *upto,
                              uint64_t *most)
{
    unsigned int count = 0;
    *upto = 0;
    *most = 0;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        uint64_t at;
        uint64_t size;

        if (fake->commands[i] != afpReadExt) {
            continue;
        }

        memcpy(&at, fake->requests[i] + 4, sizeof(at));
        memcpy(&size, fake->requests[i] + 12, sizeof(size));
        at = ntoh64(at);
        size = ntoh64(size);
        *upto = at + size > *upto ? at + size : *upto;
        *most = size > *most ? size : *most;
        count++;
    }

    if (fake->ncommands >= sizeof(fake->commands)) {
        count = UINT_MAX;
    }

    pthread_mutex_unlock(&fake->lock);
    return count;
}

/*!
 * @brief Read a fork's bytes and compare each with the fake server's file's
 *
 * @param[in]     volume  the fork's volume
 * @param[in,out] fp      the fork
 * @param[in]     offset  where the read starts
 * @param[in]     size    its bytes
 * @param[out]    eof     the read's end mark
 * @returns the bytes read, the read's negative errno, or -EBADMSG where a
 *          byte differs
 */
static int read_bytes(struct afp_volume *volume, struct afp_file_info *fp,
                      uint64_t offset, size_t size, int *eof)
{
    char *buf = malloc(size);
    int n;

    if (!buf) {
        return -ENOMEM;
    }

    n = ml_read(volume, buf, size, (off_t) offset, fp, eof);

    for (int i = 0; i < n; i++) {
        if ((unsigned char) buf[i] != afp_fake_server_byte(offset + i)) {
            n = -EBADMSG;
        }
    }

    free(buf);
    return n;
}

/*!
 * @brief read_bytes() on a socketpair session's volume
 *
 * @param[in]     fake    the fake server
 * @param[in,out] fp      the fork
 * @param[in]     offset  where the read starts
 * @param[in]     size    its bytes
 * @param[out]    eof     the read's end mark
 * @returns read_bytes()'s answer
 */
static int read_check(struct afp_fake_server *fake, struct afp_file_info *fp,
                      uint64_t offset, size_t size, int *eof)
{
    return read_bytes(&fake->volume, fp, offset, size, eof);
}

/*! @brief A read on a thread of its own */
struct reading {
    struct afp_volume *volume;
    struct afp_file_info *fp;
    uint64_t at;
    size_t size;
    int eof;
    int result;     /*!< read_check()'s answer, under the points' lock */
    int done;       /*!< whether it has answered, under the points' lock */
    pthread_t thread;
};

/*!
 * @brief Run a struct reading's read, then tell the case it has answered
 *
 * @param[in,out] arg  the struct reading
 * @returns NULL
 */
static void *read_apart(void *arg)
{
    struct reading *r = arg;
    int eof = 0;
    int result = read_bytes(r->volume, r->fp, r->at, r->size, &eof);
    pthread_mutex_lock(&points_lock);
    r->eof = eof;
    r->result = result;
    r->done = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief Start a fork's read on a thread of its own
 *
 * @param[out]    r       the read
 * @param[in]     volume  the fork's volume
 * @param[in,out] fp      the fork
 * @param[in]     offset  where the read starts
 * @param[in]     size    its bytes
 * @returns 0, or -1 where the thread is not made
 */
static int start_read_on(struct reading *r, struct afp_volume *volume,
                         struct afp_file_info *fp, uint64_t offset,
                         size_t size)
{
    r->volume = volume;
    r->fp = fp;
    r->at = offset;
    r->size = size;
    r->eof = 0;
    r->result = 0;
    r->done = 0;
    return pthread_create(&r->thread, NULL, read_apart, r) == 0 ? 0 : -1;
}

/*!
 * @brief start_read_on() on a socketpair session's volume
 *
 * @param[out]    r       the read
 * @param[in]     fake    the fake server
 * @param[in,out] fp      the fork
 * @param[in]     offset  where the read starts
 * @param[in]     size    its bytes
 * @returns start_read_on()'s answer
 */
static int start_read(struct reading *r, struct afp_fake_server *fake,
                      struct afp_file_info *fp, uint64_t offset, size_t size)
{
    return start_read_on(r, &fake->volume, fp, offset, size);
}

/*!
 * @brief Wait until a read on its own thread has answered, or until a count
 *        of the points reaches a value first
 *
 * @param[in,out] r        the read, joined once it has answered
 * @param[in]     counter  a count written under the points' lock, or NULL
 * @param[in]     count    the value of counter that ends the wait
 * @returns the read's answer, or INT_MIN where it has not answered
 */
static int end_read(struct reading *r, const unsigned int *counter,
                    unsigned int count)
{
    struct timespec dead;
    int waited = 0;
    int done;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!r->done && (!counter || *counter < count) && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    done = r->done;
    pthread_mutex_unlock(&points_lock);

    if (!done) {
        return INT_MIN;
    }

    pthread_join(r->thread, NULL);
    return r->result;
}

/*!
 * @brief The offset of the first FPReadExt the fake server recorded
 *
 * @param[in] fake  the fake server
 * @returns the offset, or UINT64_MAX where it recorded none
 */
static uint64_t first_asked(struct afp_fake_server *fake)
{
    uint64_t first = UINT64_MAX;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands && first == UINT64_MAX; i++) {
        if (fake->commands[i] == afpReadExt) {
            memcpy(&first, fake->requests[i] + 4, sizeof(first));
            first = ntoh64(first);
        }
    }

    pthread_mutex_unlock(&fake->lock);
    return first;
}

/*!
 * @brief The posts the port has linked
 *
 * @param[in] server  the port's server
 * @returns the count, read under the state lock
 */
static unsigned int posted(struct afp_server *server)
{
    unsigned int posts;
    pthread_mutex_lock(&server->ring.lock);
    posts = (unsigned int) server->port.posts;
    pthread_mutex_unlock(&server->ring.lock);
    return posts;
}

/*!
 * @brief Close a case's forks and stop its session, then check that every
 *        quantum mapped has been unmapped
 *
 * @param[in,out] fake   the fake server
 * @param[in,out] forks  the forks, NULL ones passed over
 * @param[in]     count  forks in forks
 * @returns 0, or -1 where a quantum stays mapped
 */
static int finish(struct afp_fake_server *fake, struct afp_file_info **forks,
                  unsigned int count)
{
    for (unsigned int i = 0; i < count; i++) {
        if (forks[i]) {
            ml_close(&fake->volume, forks[i]);
            fork_record_put(forks[i]);
        }
    }

    hold_acts(0);
    let_go_held(0, 1);
    let_go_held(1, 1);
    let_go_held(2, 1);

    if (fake->server) {
        afp_fake_server_stop(fake);
    }

    return tally(&maps) == tally(&unmaps) ? 0 : -1;
}

/*!
 * @brief Whether a server's first window is open
 *
 * @param[in] server  the server
 * @returns 1 where the ring made it and its gate is open
 */
static int window_open(struct afp_server *server)
{
    return server->ahead_ring.made > 0
           && rings_window_open(rings_window(server, 0));
}

/*!
 * @brief Whether a read session's first window is open
 *
 * @param[in] fake  the fake server
 * @returns window_open()'s answer for its server
 */
static int first_window_open(const struct afp_fake_server *fake)
{
    return window_open(fake->server);
}

/*!
 * @brief Reads in order read ahead off the reader's thread, each quantum
 *        once, and a read at the file's end answers no byte and the end
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reads_in_order_read_ahead(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM) {
        ret = 2;
    } else if (settle(&fake) != 0) {
        ret = 3;
    } else if (asked_at(&fake, QUANTUM) != 1
               || asked_at(&fake, 3 * QUANTUM) != 1) {
        ret = 4;
    }

    for (uint64_t at = QUANTUM; ret == 0 && at < 8 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 5;
        }
    }

    if (ret == 0 && (read_check(&fake, fp, 8 * QUANTUM, QUANTUM, &eof) != 0
                     || !eof)) {
        ret = 6;
    } else if (ret == 0 && settle(&fake) != 0) {
        ret = 7;
    }

    for (uint64_t at = 0; ret == 0 && at <= 8 * QUANTUM; at += QUANTUM) {
        if (asked_at(&fake, at) != 1) {
            ret = 8;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 9;
    }

    return ret;
}

/*!
 * @brief A read smaller than 64 KiB past a file's start opens no window, and
 *        one of 64 KiB opens one
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_of_64_kib_opens_a_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, QUANTUM, 4096, &eof) != 4096) {
        ret = 2;
    } else if (rings_windows_taken(fake.server) != 0) {
        ret = 3;
    } else if (read_check(&fake, fp, 4 * QUANTUM, QUANTUM, &eof)
               != (int) QUANTUM) {
        ret = 4;
    } else if (rings_windows_taken(fake.server) != 1) {
        ret = 5;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/* How utest_a_short_file_is_read_whole() reads its file */
#define AT_START 0
#define OF_ONE 1
#define PAST_START 2
#define RAISED 3
#define LONGER 4
#define EXACT 5

/*!
 * @brief A file within the prefetch read in small pieces from its start is
 *        asked whole; a read past its start, or a longer file, as asked
 *
 * @param[in] how  AT_START, OF_ONE (a window of one), PAST_START, RAISED (a
 *                 prefetch of four), LONGER (three quanta) or EXACT (one)
 * @returns 0, or the number of the step that failed
 */
static int utest_a_short_file_is_read_whole(int how)
{
    const int alone = how == PAST_START || how == LONGER;
    const uint32_t length = how == RAISED || how == LONGER ? 3 * QUANTUM
                            : how == EXACT ? QUANTUM : 40 * 1024;
    const uint64_t first = how == PAST_START ? 4096 : 0;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, how == OF_ONE ? 1 : 4, how == RAISED ? 4 : 1,
                      length) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    for (uint64_t at = first; ret == 0 && at < (alone ? first + 1 : length);
            at += 4096) {
        if (read_check(&fake, fp, at, 4096, &eof) != 4096) {
            ret = 2;
        }
    }

    /* Whole: its places reach a byte past it, and the end, unless it ends on
     * a quantum */
    if (ret == 0 && !alone && length % QUANTUM && !eof) {
        ret = 3;
    } else if (ret == 0 && settle(&fake) != 0) {
        ret = 4;
    } else if (ret == 0 && read_asks(&fake, &upto, &most)
               != (how == RAISED ? 3U : 1U)) {
        ret = 5;
    } else if (ret == 0 && !alone
               && upto != length + (length % QUANTUM != 0)) {
        ret = 6;
    } else if (ret == 0 && most != (alone ? 4096
                                    : length % QUANTUM ? length + 1 : QUANTUM)) {
        ret = 7;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A read past the window's next offset within its reach claims and
 *        sends the places before its own, the kernel's reads out of order
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reads_out_of_order_are_served(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 8, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        hold_acts(1);

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        } else if (read_check(&fake, fp, 2 * QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM) {
            ret = 3;
        } else if (afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0) {
            ret = 4;
        } else if (asked_at(&fake, QUANTUM) != 1
                   || asked_at(&fake, 2 * QUANTUM) != 1
                   || afp_fake_server_count(&fake, afpReadExt) != 3) {
            ret = 5;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A stat whose reply stores another date closes the window, and the
 *        next read opens one on the record's values
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_of_another_date_closes_the_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0) {
        ret = 2;
    } else {
        fake.params_date = htonl(FILE_DATE + 5);

        if (ml_getattr_fresh(&fake.volume, "/file", &st) != 0) {
            ret = 3;
        } else if (first_window_open(&fake)) {
            ret = 4;
        } else if (read_check(&fake, fp, QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM || settle(&fake) != 0) {
            ret = 5;
        } else if (asked_at(&fake, QUANTUM) != 2 || !first_window_open(&fake)) {
            ret = 6;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A write through another fork into the window's asked bytes closes it
 *        at its answer, a resource fork's write none
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_closes_the_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct afp_file_info view;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &forks[1]) != 0) {
        ret = 1;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0) {
        ret = 2;
    } else {
        /* The resource fork's view of the file writes into no data window. */
        view = *forks[1];
        view.resource = AFP_META_RESOURCE;
        ll_fork_changed(&fake.volume, &view, 0, 0);

        if (!first_window_open(&fake)) {
            ret = 3;
        } else if (ml_write(&fake.volume, "written", 7, QUANTUM, 0, forks[1])
                   != 7) {
            ret = 4;
        } else if (first_window_open(&fake)) {
            ret = 5;
        }
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A write's answer past the window's asked bytes and its file's end
 *        keeps the window, its stamp's length raised to the write's end
 *
 * @param[in] through  1 for a write through, 0 for one behind
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_past_the_asked_bytes_keeps_the_window(int through)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    if (start_session(&fake, 4, 4, 1, 8 * QUANTUM) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;

    if (ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file",
                       through ? O_WRONLY | O_SYNC : O_WRONLY, &forks[1])
            != 0) {
        ret = 2;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0) {
        ret = 3;
    } else if (ml_write(&fake.volume, "written", 7, 9 * QUANTUM, 0, forks[1])
               != 7) {
        ret = 4;
    } else if (read_check(&fake, forks[0], QUANTUM, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0) {
        ret = 5;
    } else if (asked_at(&fake, QUANTUM) != 1 || !first_window_open(&fake)) {
        ret = 6;
    } else if (__atomic_load_n(&rings_window(fake.server, 0)->stamp.size,
                               __ATOMIC_RELAXED) != 9 * QUANTUM + 7) {
        ret = 7;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A write's answer that meets a window's first or last asked byte
 *        closes the window
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_into_the_asked_bytes_closes_the_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    /* The bytes asked once the read's own place has slid: one to four quanta
     * after the first read, two to five after the second */
    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &forks[1]) != 0) {
        ret = 1;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, "written", 7, QUANTUM - 6, 0, forks[1])
               != 7 || first_window_open(&fake)) {
        ret = 3;
    } else if (read_check(&fake, forks[0], QUANTUM, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0
               || !first_window_open(&fake)) {
        ret = 4;
    } else if (ml_write(&fake.volume, "written", 7, 5 * QUANTUM - 1, 0,
                        forks[1]) != 7 || first_window_open(&fake)) {
        ret = 5;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A window that asked to its file's end closes at the answer of a
 *        write past it, and a read of its last place reads past the old end
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_asked_to_its_end_closes_at_a_write_past_it(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    /* The end inside the last place, whose answer says it */
    if (start_reading(&fake, 4, 1, 4 * QUANTUM - 4096) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &forks[1]) != 0) {
        ret = 1;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0
               || asked_at(&fake, 3 * QUANTUM) != 1) {
        ret = 2;
    } else if (ml_write(&fake.volume, "written", 7, 4 * QUANTUM, 0, forks[1])
               != 7 || first_window_open(&fake)) {
        ret = 3;
    } else if (read_check(&fake, forks[0], 3 * QUANTUM, QUANTUM, &eof)
               != (int) QUANTUM || eof) {
        ret = 4;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A change of a file with no node ID closes every window of the ring
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_change_with_no_node_id_closes_every_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0) {
        ret = 1;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0) {
        ret = 2;
    } else {
        fake.params_cnid = 0;

        if (ml_open(&fake.volume, "/other", O_RDWR, &forks[1]) != 0
                || forks[1]->cnid != 0 || !first_window_open(&fake)) {
            ret = 3;
        } else if (ml_write(&fake.volume, "written", 7, 0, 0, forks[1])
                   != 7) {
            ret = 4;
        } else if (first_window_open(&fake)) {
            ret = 5;
        }
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief An open whose answer shows another date closes the file's windows,
 *        and one that shows the same closes none
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_open_of_another_date_closes_the_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[3] = { NULL, NULL, NULL };
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0) {
        ret = 1;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/file", O_RDONLY, &forks[1]) != 0
               || !first_window_open(&fake)) {
        ret = 3;
    } else {
        fake.params_date = htonl(FILE_DATE + 7);

        if (ml_open(&fake.volume, "/file", O_RDONLY, &forks[2]) != 0
                || first_window_open(&fake)) {
            ret = 4;
        }
    }

    if (finish(&fake, forks, 3) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A fork opened with no stat opens a window on the open's stamp at a
 *        read of 64 KiB; one whose open answers no date reads as asked
 *
 * @param[in] no_date  1 for an open that answers the length alone
 * @returns 0, or the number of the step that failed
 */
static int utest_the_open_gives_the_stamp(int no_date)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0) {
        ret = 1;
    } else {
        fake.open_no_date = (uint8_t) no_date;

        if (ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0
                || fp->stamped == no_date) {
            ret = 2;
        } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 3;
        } else if (rings_windows_taken(fake.server) != (unsigned int) !no_date) {
            ret = 4;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief An exchange closes the windows of both its files
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_exchange_ends_the_windows(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0) {
        ret = 2;
    } else if (ml_exchange(&fake.volume, "/file", "/other") != 0) {
        ret = 3;
    } else if (first_window_open(&fake) || fp->cnid != FILE_CNID
               || strcmp(fp->name, "other") != 0) {
        ret = 4;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A place the server refuses gives the read none of its bytes: the
 *        window closes and the read goes as asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_place_reads_as_asked(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        /* The window's second ask, its place at a quantum, is refused. */
        fake.refuse = afpReadExt;
        fake.refuse_skip = 1;

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                || settle(&fake) != 0) {
            ret = 2;
        } else if (read_check(&fake, fp, QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM) {
            ret = 3;
        } else if (settle(&fake) != 0 || asked_at(&fake, QUANTUM) != 2
                   || rings_windows_taken(fake.server) != 0) {
            ret = 4;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A fork's close detaches its window and gives its asks up, its entry
 *        back, its FPCloseFork answered while a given-up FPReadExt is held
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_gives_the_reads_up(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        /* The window's ask at three quanta, its fourth FPReadExt, waits aside */
        hold_aside(&fake, afpReadExt);
        pthread_mutex_lock(&fake.hold_mutex);
        fake.hold_skip = 3;
        pthread_mutex_unlock(&fake.hold_mutex);
    }

    if (ret == 0 && (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                     || settle(&fake) != 0
                     || rings_windows_taken(fake.server) != 1
                     || afp_fake_server_wait_held(&fake) != 0)) {
        ret = 2;
    } else if (ret == 0) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
        fp = NULL;

        if (rings_windows_taken(fake.server) != 0 || first_window_open(&fake)) {
            ret = 3;
        } else if (afp_fake_server_count(&fake, afpCloseFork) != 1) {
            ret = 4;
        }
    }

    afp_fake_server_release(&fake);

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief With every window of the ring taken, a read that would open one goes
 *        as asked and takes no lock of the opening
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_full_ring_reads_as_asked(void)
{
    struct afp_fake_server fake;
    struct afp_window *taken[AFP_RING_ENTRIES];
    struct afp_file_info *fp = NULL;
    unsigned int n = 0;
    unsigned int locks;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 1, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    while (ret == 0 && n < AFP_RING_ENTRIES
            && (taken[n] = take_window(fake.server, 1000 + n)) != NULL) {
        n++;
    }

    if (ret == 0 && n != AFP_RING_ENTRIES) {
        ret = 2;
    } else if (ret == 0) {
        locks = counted(&ring_locks) + counted(&openings);

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 3;
        } else if (counted(&ring_locks) + counted(&openings) != locks
                   || fp->window != NULL) {
            ret = 4;
        }
    }

    while (n > 0) {
        rings_window_give(fake.server, taken[--n]);
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A window whose gate another thread closed while its post waits
 *        claims nothing at the deferred sender's act
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_closed_windows_post_claims_none(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    unsigned int sent;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        hold_acts(1);
        sent = counted(&sends);

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                || counted(&sends) != sent + 1) {
            ret = 2;
        } else {
            fake.params_date = htonl(FILE_DATE + 9);

            if (ml_getattr_fresh(&fake.volume, "/file", &st) != 0
                    || first_window_open(&fake)) {
                ret = 3;
            } else {
                hold_acts(0);

                if (settle(&fake) != 0 || counted(&sends) != sent + 1) {
                    ret = 4;
                }
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief An ask whose window's gate reads closed is refused at its slot and
 *        never reaches the server; an open gate's ask goes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_closed_gate_refuses_the_ask(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_call call;
    struct afp_rx_buffer rx;
    char data[100];
    unsigned char gate = 0;
    int rc;
    int ret = 0;
    memset(&rx, 0, sizeof(rx));
    rx.data = data;
    rx.maxsize = sizeof(data);

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if ((rc = afp_readext_ask(fake.server, fp->forkid, fp->session, 0,
                                     sizeof(data), &gate,
                                     DSI_SEND_NO_RECONNECT, &call, &rx))
               != AFP_NEVER_LEFT) {
        /* An ask that went holds the case's storage until its reply. */
        if (rc == 0) {
            afp_call_wait(&call);
        }

        ret = 2;
    } else if (afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0
               || afp_fake_server_count(&fake, afpReadExt) != 0) {
        ret = 3;
    } else {
        gate = DSI_GATE_OPEN;

        if (afp_readext_ask(fake.server, fp->forkid, fp->session, 0,
                            sizeof(data), &gate, DSI_SEND_NO_RECONNECT, &call,
                            &rx) != 0 || afp_call_wait(&call) != kFPNoErr
                || rx.size != sizeof(data)) {
            ret = 4;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/* The rounds a fork's writes and its reads race */
#define RACED_ROUNDS 400U

/*! @brief A fork written in a loop, beside its reads */
struct writing {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;
    int failed;
};

/*!
 * @brief Write past a fork's end again and again, raising its recorded length,
 *        each answer closing only a window that asked to the end
 *
 * @param[in,out] arg  the struct writing
 * @returns NULL
 */
static void *write_again(void *arg)
{
    struct writing *w = arg;

    for (unsigned int i = 0; i < RACED_ROUNDS; i++) {
        if (ml_write(&w->fake->volume, "written", 7,
                     (off_t)(8 * QUANTUM + 7 * i), 0, w->fp) != 7) {
            w->failed = 1;
        }
    }

    return NULL;
}

/*!
 * @brief A fork's recorded length raised by its writes while its reads open
 *        windows on it: no race, under ThreadSanitizer
 *
 * Each read past the window's places closes it, so every other read opens;
 * each write's closer loads the offsets an opening stores beside it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_writes_beside_openings_race_no_length(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct writing writer = { &fake, NULL, 0 };
    pthread_t thread;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &fp) != 0) {
        ret = 1;
    } else {
        writer.fp = fp;
        __atomic_store_n(&points_quiet, 1, __ATOMIC_RELAXED);

        if (pthread_create(&thread, NULL, write_again, &writer) != 0) {
            ret = 2;
        } else {
            for (unsigned int i = 0; i < RACED_ROUNDS; i++) {
                uint64_t at = (i % 2) * 6 * QUANTUM;

                if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
                    ret = 3;
                }

                /* On one CPU the writer's answer lands before the opening. */
                sched_yield();
            }

            pthread_join(thread, NULL);

            if (ret == 0 && writer.failed) {
                ret = 4;
            }
        }

        __atomic_store_n(&points_quiet, 0, __ATOMIC_RELAXED);
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A reconnect closes every window of its server
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reconnect_closes_every_window(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    char buf[65536];
    unsigned int len = 0;
    unsigned int stored;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;
    fake.read_file = 1;
    fake.file_params = 1;
    fake.data_length = 8 * QUANTUM;
    fake.params_cnid = FILE_CNID;
    fake.params_date = htonl(FILE_DATE);

    if (afp_fake_server_listen(&fake) != 0) {
        return 1;
    }

    server = afp_fake_server_mount(&fake, 4, 0, 1, "/file", &volume, &fp);

    if (!server) {
        afp_fake_server_stop_listening(&fake);
        return 2;
    }

    if (ml_read(volume, buf, sizeof(buf), 0, fp, &eof) != sizeof(buf)) {
        ret = 3;
    } else if (!rings_window_open(rings_window(server, 0))) {
        ret = 4;
    } else {
        stored = counted(&end_stores);
        afp_fake_server_drop(&fake);

        if (await_count(&end_stores, stored + 1) != 0) {
            ret = 5;
        } else if (afp_server_reconnect(server, mesg, &len, sizeof(mesg))
                   != 0) {
            ret = 6;
        } else if (rings_window_open(rings_window(server, 0))) {
            ret = 7;
        }
    }

    ml_close(volume, fp);
    fork_record_put(fp);
    afp_logout(server);
    afp_server_remove(server);
    afp_fake_server_stop_listening(&fake);
    return ret;
}

/*!
 * @brief At a window's opening the reader's own quantum is first on the
 *        wire: no ask ahead leaves while the reader waits before its send
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_readers_quantum_goes_first(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r;
    unsigned int target;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        target = hold_at(0, AFPC_POINT_AHEAD_SEND, 0);

        if (start_read(&r, &fake, fp, 0, QUANTUM) != 0) {
            let_go_held(0, 1);
            ret = 2;
        } else {
            if (await_count(&held, target) != 0) {
                ret = 3;
            } else if (settle(&fake) != 0
                       || afp_fake_server_count(&fake, afpReadExt) != 0) {
                ret = 4;
            }

            let_go_held(0, 1);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 5;
            } else if (ret == 0 && (settle(&fake) != 0
                                    || first_asked(&fake) != 0
                                    || asked_at(&fake, QUANTUM) != 1)) {
                ret = 6;
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A quantum's pieces read in reverse order keep the window open, and
 *        each quantum is asked once
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_pieces_read_in_reverse_keep_the_window(void)
{
    const uint64_t piece = QUANTUM / 4;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0) {
        ret = 2;
    }

    for (uint64_t at = 2 * QUANTUM; ret == 0 && at > QUANTUM; at -= piece) {
        if (read_check(&fake, fp, at - piece, piece, &eof) != (int) piece) {
            ret = 3;
        }
    }

    if (ret == 0 && (settle(&fake) != 0 || !first_window_open(&fake))) {
        ret = 4;
    }

    for (uint64_t at = 0; ret == 0 && at < 5 * QUANTUM; at += QUANTUM) {
        if (asked_at(&fake, at) != 1) {
            ret = 5;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A file of 40,000 bytes read in the kernel's pieces, the last of
 *        24 KiB at 16 KiB, is one FPReadExt in all
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_file_in_the_kernels_pieces_is_one_ask(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 40000) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, 16384, &eof) != 16384) {
        ret = 2;
    } else if (read_check(&fake, fp, 16384, 24576, &eof) != 40000 - 16384
               || !eof) {
        ret = 3;
    } else if (settle(&fake) != 0
               || afp_fake_server_count(&fake, afpReadExt) != 1) {
        ret = 4;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A read before the window, past its reach or past its places closes
 *        it; one past its last place, short of the stamp, goes as asked whole
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reads_elsewhere_close_the_window(void)
{
    const uint64_t q = QUANTUM;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 8, 1, 32 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 4 * q, q, &eof) != (int) q
               || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 2;
    } else if (read_check(&fake, fp, 2 * q, q, &eof) != (int) q
               || first_window_open(&fake)) {
        ret = 3;
    } else if (read_check(&fake, fp, 8 * q, q, &eof) != (int) q
               || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 4;
    } else if (read_check(&fake, fp, 20 * q, q, &eof) != (int) q
               || first_window_open(&fake)) {
        ret = 5;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    if (ret != 0) {
        return ret;
    }

    /* Two places: a read past them, and one running past them short of the
     * stamp's length */
    fp = NULL;

    if (start_reading(&fake, 2, 1, 32 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 7;
    } else if (read_check(&fake, fp, 0, q, &eof) != (int) q
               || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 8;
    } else if (read_check(&fake, fp, 3 * q, q, &eof) != (int) q
               || first_window_open(&fake)) {
        ret = 9;
    } else if (read_check(&fake, fp, 8 * q, q, &eof) != (int) q
               || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 10;
    } else if (read_check(&fake, fp, 10 * q + q / 2, q, &eof) != (int) q
               || first_window_open(&fake) || settle(&fake) != 0
               || asked_at(&fake, 10 * q + q / 2) != 1) {
        ret = 11;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 12;
    }

    return ret;
}

/*!
 * @brief With 128 files each read to its end and kept open, a 129th file's
 *        read of 64 KiB opens a window: each window ended at its file's end
 *
 * @param[in] length  the files' length: four quanta, which the window's
 *                    places reach exactly, or one ending inside the fourth
 * @returns 0, or the number of the step that failed
 */
static int utest_windows_end_at_their_files_end(uint32_t length)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[AFP_RING_ENTRIES + 1];
    unsigned int n = 0;
    int eof = 0;
    int ret = 0;
    memset(forks, 0, sizeof(forks));

    if (start_reading(&fake, 4, 1, length) != 0) {
        ret = 1;
    }

    for (; ret == 0 && n < AFP_RING_ENTRIES; n++) {
        if (ml_open(&fake.volume, "/file", O_RDONLY, &forks[n]) != 0) {
            ret = 2;
        }

        for (uint64_t at = 0; ret == 0 && at < length; at += QUANTUM) {
            const uint64_t rest = length - at;

            if (read_check(&fake, forks[n], at, QUANTUM, &eof)
                    != (int)(rest < QUANTUM ? rest : QUANTUM)) {
                ret = 3;
            }
        }
    }

    if (ret == 0 && (settle(&fake) != 0
                     || ml_open(&fake.volume, "/file", O_RDONLY, &forks[n])
                     != 0)) {
        ret = 4;
    } else if (ret == 0
               && (read_check(&fake, forks[n], 0, QUANTUM, &eof)
                   != (int) QUANTUM || forks[n]->window == NULL)) {
        ret = 5;
    }

    if (finish(&fake, forks, AFP_RING_ENTRIES + 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A read of a window whose places within reach are all claimed
 *        queues no post
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_with_nothing_to_claim_posts_nothing(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int posts;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || read_check(&fake, fp, QUANTUM, 4096, &eof) != 4096
               || settle(&fake) != 0) {
        ret = 2;
    } else {
        posts = posted(fake.server);

        if (read_check(&fake, fp, QUANTUM + 4096, 4096, &eof) != 4096) {
            ret = 3;
        } else if (posted(fake.server) != posts) {
            ret = 4;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A read inside a window that frees no place takes no lock of the
 *        spare list: it returns while the case holds that lock
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_freeing_nothing_takes_no_spare_lock(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r;
    int reading = 0;
    int eof = 0;
    int ret = 0;
    int rc = INT_MIN;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0) {
        ret = 2;
    } else {
        pthread_mutex_t *const spares_lock = &fake.server->spares.lock;
        /* A part of the done place at one quantum */
        pthread_mutex_lock(spares_lock);
        reading = start_read(&r, &fake, fp, QUANTUM, 4096) == 0;
        rc = reading ? end_read(&r, NULL, 0) : INT_MIN;
        pthread_mutex_unlock(spares_lock);

        if (rc != 4096) {
            ret = 3;
        }
    }

    if (reading && rc == INT_MIN && end_read(&r, NULL, 0) == INT_MIN) {
        /* A reader that never answered holds the session. */
        return ret;
    }

    if (ret == 0 && (settle(&fake) != 0 || asked_at(&fake, QUANTUM) != 1)) {
        ret = 4;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A fork that wrote four quanta to an empty file reads them back
 *        ahead with no stat
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_written_quanta_are_read_back_ahead(void)
{
    static const char piece[16384];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 0) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &fp) != 0) {
        ret = 1;
    }

    for (uint64_t at = 0; ret == 0 && at < 4 * QUANTUM; at += sizeof(piece)) {
        if (ml_write(&fake.volume, piece, sizeof(piece), (off_t) at, 0, fp)
                != (int) sizeof(piece)) {
            ret = 2;
        }
    }

    if (ret == 0 && (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                     || settle(&fake) != 0)) {
        ret = 3;
    } else if (ret == 0 && asked_at(&fake, QUANTUM) != 1) {
        ret = 4;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A length a stat showed while the fork had no window reaches the
 *        fork's next window once the record has lapsed
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_length_shown_with_no_window_is_kept(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 2 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        fake.data_length = 8 * QUANTUM;

        if (ml_getattr_fresh(&fake.volume, "/file", &st) != 0
                || st.st_size != 8 * QUANTUM) {
            ret = 2;
        } else {
            dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "file", 0);

            if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                    || settle(&fake) != 0) {
                ret = 3;
            } else if (asked_at(&fake, 2 * QUANTUM) != 1
                       || asked_at(&fake, 3 * QUANTUM) != 1) {
                ret = 4;
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A reader opened before another's writes past the end reads ahead
 *        past the old length once their answers closed its window, no stat
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reader_before_writes_reads_past_the_old_length(void)
{
    static const char piece[4096];
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 2 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0) {
        ret = 1;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/file", O_RDWR, &forks[1]) != 0
               || ml_write(&fake.volume, piece, sizeof(piece),
                           (off_t)(8 * QUANTUM - sizeof(piece)), 0, forks[1])
               != (int) sizeof(piece) || first_window_open(&fake)) {
        ret = 3;
    } else if (read_check(&fake, forks[0], QUANTUM, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0) {
        ret = 4;
    } else if (asked_at(&fake, 2 * QUANTUM) != 1) {
        ret = 5;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A reader whose window's make fails reads as asked with no entry
 *        made, and the next opener makes the entry
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_make_reads_as_asked(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;
    int rc;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        fail_makes(&fake.server->ahead_ring);
        rc = read_check(&fake, fp, 0, QUANTUM, &eof);
        fail_makes(NULL);

        if (rc != (int) QUANTUM || fake.server->ahead_ring.made != 0
                || rings_windows_taken(fake.server) != 0 || fp->window) {
            ret = 2;
        } else if (read_check(&fake, fp, QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM || fake.server->ahead_ring.made != 1
                   || !first_window_open(&fake)) {
            ret = 3;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief Two readers of one quantum: the second, held before its copy while
 *        the first reads to its end or a stat closes the window, has its bytes
 *
 * @param[in] closer  1 for the stat in place of the first reader
 * @returns 0, or the number of the step that failed
 */
static int utest_two_readers_of_one_quantum(int closer)
{
    const size_t piece = QUANTUM / 4;
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct reading second;
    struct stat st;
    unsigned int target;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0) {
        ret = 1;
    }

    /* Four reads in a row, then the fifth opens a window at a quantum. */
    for (uint64_t at = 0; ret == 0 && at <= QUANTUM; at += piece) {
        if (read_check(&fake, forks[0], at, piece, &eof) != (int) piece) {
            ret = 2;
        }
    }

    if (ret == 0 && (settle(&fake) != 0 || !first_window_open(&fake))) {
        ret = 3;
    } else if (ret == 0) {
        target = hold_at(0, AFPC_POINT_AHEAD_COPY, 0);

        if (start_read(&second, &fake, forks[0], QUANTUM + piece, piece)
                != 0) {
            let_go_held(0, 1);
            ret = 4;
        } else {
            if (await_count(&held, target) != 0) {
                ret = 5;
            } else if (!closer
                       && read_check(&fake, forks[0], QUANTUM + 2 * piece,
                                     2 * piece, &eof) != (int)(2 * piece)) {
                ret = 6;
            } else if (closer) {
                fake.params_date = htonl(FILE_DATE + 3);

                if (ml_getattr_fresh(&fake.volume, "/file", &st) != 0
                        || first_window_open(&fake) || settle(&fake) != 0
                        || ml_open(&fake.volume, "/file", O_RDONLY, &forks[1])
                        != 0 || read_check(&fake, forks[1], 0, QUANTUM, &eof)
                        != (int) QUANTUM) {
                    ret = 7;
                }
            }

            if (ret == 0 && settle(&fake) != 0) {
                ret = 8;
            }

            let_go_held(0, 1);

            if (end_read(&second, NULL, 0) != (int) piece && ret == 0) {
                ret = 9;
            }
        }
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 10;
    }

    return ret;
}

/*!
 * @brief A claimed place whose send is refused is never marked asked: its
 *        reader, waiting on the claim, reads as asked
 *
 * The deferred sender waits at its first send while a stat closes the window.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_claim_is_never_asked(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r;
    struct stat st;
    unsigned int target;
    unsigned int waits;
    int started = 0;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        target = hold_at(0, AFPC_POINT_AHEAD_SEND, 1);
        waits = counted(&claim_waits);

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                || await_count(&held, target) != 0) {
            ret = 2;
        } else if (!(started = start_read(&r, &fake, fp, QUANTUM, 4096) == 0)
                   || await_count(&claim_waits, waits + 1) != 0) {
            ret = 3;
        } else {
            fake.params_date = htonl(FILE_DATE + 4);

            if (ml_getattr_fresh(&fake.volume, "/file", &st) != 0
                    || first_window_open(&fake)) {
                ret = 4;
            }
        }

        let_go_held(0, 1);

        if (started && end_read(&r, NULL, 0) != 4096) {
            /* A reader that never answered holds the session. */
            return ret ? ret : 5;
        }

        if (ret == 0 && (settle(&fake) != 0
                         || asked_at(&fake, QUANTUM) != 1)) {
            ret = 6;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief Two readers waiting at two claimed places, the later claim's send
 *        refused: both return
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_two_readers_at_claimed_places(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading reads[2];
    struct stat st;
    unsigned int target;
    unsigned int waits;
    unsigned int on = 0;
    unsigned int ended = 0;
    int eof = 0;
    int ret = 0;
    int rc;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        target = hold_at(0, AFPC_POINT_AHEAD_SEND, 1);
        waits = counted(&claim_waits);

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                || await_count(&held, target) != 0) {
            ret = 2;
        }

        while (ret == 0 && on < 2) {
            if (start_read(&reads[on], &fake, fp, (on + 1) * QUANTUM, 4096)
                    != 0) {
                ret = 3;
            } else {
                on++;
            }
        }

        if (ret == 0 && await_count(&claim_waits, waits + 2) != 0) {
            ret = 4;
        } else if (ret == 0) {
            /* The first claim's send goes; the later one's waits. */
            target = hold_at(0, AFPC_POINT_AHEAD_SEND, 0);
            let_go_held(0, 0);

            if (await_count(&held, target) != 0) {
                ret = 5;
            } else if ((rc = end_read(&reads[0], NULL, 0)) != 4096) {
                ended = rc != INT_MIN;
                ret = 6;
            } else {
                ended = 1;
                fake.params_date = htonl(FILE_DATE + 6);

                if (ml_getattr_fresh(&fake.volume, "/file", &st) != 0
                        || first_window_open(&fake)) {
                    ret = 7;
                }
            }
        }

        let_go_held(0, 1);

        for (unsigned int i = ended; i < on; i++) {
            if ((rc = end_read(&reads[i], NULL, 0)) == INT_MIN) {
                /* A reader that never answered holds the session. */
                return ret ? ret : 8;
            }

            if (rc != 4096 && ret == 0) {
                ret = 8;
            }
        }

        if (ret == 0 && (settle(&fake) != 0
                         || asked_at(&fake, QUANTUM) != 1
                         || asked_at(&fake, 2 * QUANTUM) != 1)) {
            ret = 9;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 10;
    }

    return ret;
}

/*!
 * @brief A reader whose own send is refused reads as asked and waits on no
 *        claim of the window's
 *
 * Its read spans a place the deferred sender claimed, held at its send, and
 * one the reader claims; a stat closes the window before the reader's send.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_reader_waits_on_no_claim(void)
{
    const uint64_t q = QUANTUM;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading first;
    struct reading r;
    struct stat st;
    unsigned int target;
    unsigned int waits;
    int started = 0;
    int ret = 0;
    int rc;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        /* The deferred sender claims before the first read slides, so its
         * claims end at the opening's reach and leave the read's last place. */
        target = hold_at(0, AFPC_POINT_AHEAD_SEND, 1);
        hold_at(1, AFPC_POINT_AHEAD_COPY, 0);

        if (start_read(&first, &fake, fp, 0, q) != 0) {
            ret = 2;
        } else {
            int arrived = await_count(&held, target + 1);
            let_go_held(1, 1);

            if ((rc = end_read(&first, NULL, 0)) == INT_MIN) {
                return 2;
            }

            ret = rc != (int) q || arrived != 0 ? 2 : 0;
        }

        if (ret == 0) {
            target = hold_at(1, AFPC_POINT_AHEAD_SEND, 0);
            waits = counted(&claim_waits);

            if (start_read(&r, &fake, fp, 3 * q + q / 2, q) != 0) {
                ret = 3;
            } else {
                started = 1;
                fake.params_date = htonl(FILE_DATE + 8);

                if (await_count(&held, target) != 0
                        || ml_getattr_fresh(&fake.volume, "/file", &st) != 0
                        || first_window_open(&fake)) {
                    ret = 4;
                }
            }
        }

        let_go_held(1, 1);

        if (started) {
            rc = end_read(&r, &claim_waits, waits + 1);

            if (rc != (int) q && ret == 0) {
                ret = 5;
            }

            let_go_held(0, 1);

            if (rc == INT_MIN && end_read(&r, NULL, 0) == INT_MIN) {
                return ret;
            }
        }

        let_go_held(0, 1);
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A window closed once a reader's first claim was sent sends none of
 *        its later claims, and the read goes as asked
 *
 * The case holds the window's lock across the close, so the reader ends its
 * first claim after it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_between_claims_sends_no_more(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r;
    unsigned int target;
    unsigned int sent = 0;
    int reading = 0;
    int eof = 0;
    int ret = 0;
    int rc;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        hold_acts(1);

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    /* Its claims at one, two and three quanta, the first held before its
     * send and then at the server */
    if (ret == 0) {
        struct afp_window *w = rings_window(fake.server, 0);
        fake.hold = afpReadExt;
        target = hold_at(0, AFPC_POINT_AHEAD_SEND, 0);
        reading = start_read(&r, &fake, fp, 3 * QUANTUM, QUANTUM) == 0;

        if (!reading || await_count(&held, target) != 0) {
            ret = 3;
        } else {
            pthread_mutex_lock(&w->lock);
            sent = counted(&sends);
            let_go_held(0, 1);

            if (afp_fake_server_wait_held(&fake) != 0) {
                ret = 4;
            }

            ll_fork_changed(&fake.volume, fp, 0, 0);
            pthread_mutex_unlock(&w->lock);
        }
    }

    let_go_held(0, 1);
    afp_fake_server_release(&fake);

    if (reading && (rc = end_read(&r, NULL, 0)) != (int) QUANTUM) {
        if (rc == INT_MIN) {
            /* A reader that never answered holds the session. */
            return ret ? ret : 5;
        }

        ret = ret ? ret : 5;
    }

    if (ret == 0 && counted(&sends) != sent) {
        ret = 6;
    }

    hold_acts(0);

    if (ret == 0 && (settle(&fake) != 0 || asked_at(&fake, 2 * QUANTUM) != 0
                     || asked_at(&fake, 3 * QUANTUM) != 1)) {
        ret = 7;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A place whose reply ends short of its range at kFPNoErr closes the
 *        window, and the read goes as asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_short_place_reads_as_asked(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        /* The window's second ask, its place at a quantum */
        fake.read_short = 4096;
        fake.read_short_skip = 1;

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                || settle(&fake) != 0) {
            ret = 2;
        } else if (read_check(&fake, fp, QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM) {
            ret = 3;
        } else if (settle(&fake) != 0 || asked_at(&fake, QUANTUM) != 2
                   || rings_windows_taken(fake.server) != 0) {
            ret = 4;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/* The metadata changes utest_a_metadata_change_closes_nothing() makes */
#define CHANGE_MODE 0
#define CHANGE_XATTR 1
#define CHANGE_TIMES 2

/*!
 * @brief A change of the file's mode, of an extended attribute or of its
 *        times closes no window, its record cached by a stat before it
 *
 * @param[in] change  CHANGE_MODE, CHANGE_XATTR or CHANGE_TIMES
 * @returns 0, or the number of the step that failed
 */
static int utest_a_metadata_change_closes_nothing(int change)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct utimbuf times = { 1000, 2000 };
    struct stat st;
    int eof = 0;
    int ret = 0;
    int rc = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0
               || ml_getattr_fresh(&fake.volume, "/file", &st) != 0
               || !first_window_open(&fake)) {
        ret = 2;
    } else {
        if (change == CHANGE_MODE) {
            fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
            rc = ml_chmod(&fake.volume, "/file", 0600);
        } else if (change == CHANGE_XATTR) {
            fake.volume.attributes |= kSupportsExtAttrs;
            rc = ml_setxattr(&fake.volume, "/file", "user.note", "n", 1, 0);
        } else {
            rc = ml_utime(&fake.volume, "/file", &times);
        }

        if (rc != 0 || afp_fake_server_count(&fake, change == CHANGE_XATTR
                                             ? afpSetExtAttr
                                             : afpSetFileDirParms) != 1) {
            ret = 3;
        } else if (!first_window_open(&fake)) {
            ret = 4;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A window's asks take no quantum before their replies come: with the
 *        fake server holding the first FPReadExt, none is taken
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_no_quantum_is_taken_before_a_reply(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r;
    unsigned int taken;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        taken = counted(&quantum_takes);
        fake.hold = afpReadExt;

        if (start_read(&r, &fake, fp, 0, QUANTUM) != 0) {
            ret = 2;
        } else {
            if (afp_fake_server_wait_held(&fake) != 0
                    || await_port(fake.server) != 0) {
                ret = 3;
            } else if (counted(&quantum_takes) != taken) {
                ret = 4;
            }

            afp_fake_server_release(&fake);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 5;
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A read at a place answered kFPEOFErr with no payload, its file cut
 *        below its stamp, answers the end and ends the window
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_file_cut_below_its_stamp_ends_the_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 4 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        fake.data_length = QUANTUM + QUANTUM / 2;

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                || settle(&fake) != 0) {
            ret = 2;
        } else if (read_check(&fake, fp, 2 * QUANTUM, QUANTUM, &eof) != 0
                   || !eof || rings_windows_taken(fake.server) != 0) {
            ret = 3;
        } else {
            fake.data_length = 4 * QUANTUM;

            if (read_check(&fake, fp, 2 * QUANTUM, QUANTUM, &eof)
                    != (int) QUANTUM) {
                ret = 4;
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A window on a length its file was cut below says no end at the cut,
 *        which a write past its asked bytes can move
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_says_no_end_below_its_length(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    /* The reader's open keeps the old length, the window's: its places
     * reach 4 quanta, the last two past the cut. */
    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &forks[1]) != 0) {
        ret = 1;
    } else if (ml_ftruncate(&fake.volume, forks[1], 2 * QUANTUM) != 0
               || fake.data_length != 2 * QUANTUM) {
        ret = 2;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0 || asked_at(&fake, 3 * QUANTUM) != 1) {
        ret = 3;
    } else if (ml_write(&fake.volume, "written", 7, 6 * QUANTUM, 0, forks[1])
               != 7 || !first_window_open(&fake)) {
        ret = 4;
    } else if (read_check(&fake, forks[0], 2 * QUANTUM, QUANTUM, &eof)
               != (int) QUANTUM || eof) {
        ret = 5;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A window a store closed between its take and its opener's setup is
 *        detached by the opener, and the read goes as asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_before_the_setup_reads_as_asked(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r;
    struct stat st;
    unsigned int target;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        target = hold_at(0, AFPC_POINT_AHEAD_SETUP, 0);

        if (start_read(&r, &fake, fp, 0, QUANTUM) != 0) {
            let_go_held(0, 1);
            ret = 2;
        } else {
            if (await_count(&held, target) != 0) {
                ret = 3;
            } else {
                fake.params_date = htonl(FILE_DATE + 2);

                if (ml_getattr_fresh(&fake.volume, "/file", &st) != 0) {
                    ret = 4;
                }
            }

            let_go_held(0, 1);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 5;
            } else if (ret == 0 && (settle(&fake) != 0 || fp->window
                                    || rings_windows_taken(fake.server) != 0
                                    || asked_at(&fake, QUANTUM) != 0)) {
                ret = 6;
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A write past the end answered between a window's take and its setup
 *        gives the reader its length: a read past the old end opens a window
 *
 * @param[in] reused  1 for an entry another fork's window gave back, 0 for
 *                    one made at the take
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_before_the_setup_keeps_its_length(int reused)
{
    static const char data[] = "past the old end";
    struct afp_fake_server fake;
    struct afp_file_info *forks[3] = { NULL, NULL, NULL };
    struct reading r;
    unsigned int target;
    int eof = 0;
    int ret = 0;
    int rc;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_WRONLY, &forks[1]) != 0
            || (reused && (ml_open(&fake.volume, "/file", O_RDONLY, &forks[2])
                           != 0
                           || read_check(&fake, forks[2], 0, QUANTUM, &eof)
                           != (int) QUANTUM || settle(&fake) != 0))) {
        ret = 1;
    } else {
        /* The entry given back keeps the offsets its window asked, [1, 4)
         * quanta, which the write at 9 passes. */
        if (reused) {
            ml_close(&fake.volume, forks[2]);
            fork_record_put(forks[2]);
            forks[2] = NULL;
        }

        target = hold_at(0, AFPC_POINT_AHEAD_SETUP, 0);

        if (start_read(&r, &fake, forks[0], 0, QUANTUM) != 0) {
            let_go_held(0, 1);
            ret = 2;
        } else {
            if (await_count(&held, target) != 0
                    || fake.server->ahead_ring.made != 1
                    || ml_write(&fake.volume, data, sizeof(data),
                                (off_t)(9 * QUANTUM), 0, forks[1])
                    != (int) sizeof(data)) {
                ret = 3;
            }

            let_go_held(0, 1);

            if ((rc = end_read(&r, NULL, 0)) == INT_MIN) {
                /* A reader that never answered holds the session. */
                return ret ? ret : 4;
            }

            if (rc != (int) QUANTUM && ret == 0) {
                ret = 4;
            }
        }
    }

    if (ret == 0 && (read_check(&fake, forks[0], 8 * QUANTUM, QUANTUM, &eof)
                     != (int) QUANTUM || !forks[0]->window)) {
        ret = 5;
    }

    if (finish(&fake, forks, 3) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief The quanta a server's spare list holds
 *
 * @param[in] server  the server
 * @returns the count, read under the list's lock
 */
static unsigned int spares_held(struct afp_server *server)
{
    unsigned int count;
    pthread_mutex_lock(&server->spares.lock);
    count = server->spares.count;
    pthread_mutex_unlock(&server->spares.lock);
    return count;
}

/*!
 * @brief Free the quanta a server's spare list holds, so its next take maps
 *
 * @param[in,out] server  the server
 */
static void free_spares(struct afp_server *server)
{
    struct afp_spare spare[AFP_SPARES];
    unsigned int count;
    pthread_mutex_lock(&server->spares.lock);
    count = server->spares.count;
    memcpy(spare, server->spares.spare, count * sizeof(spare[0]));
    server->spares.count = 0;
    pthread_mutex_unlock(&server->spares.lock);
    rings_quanta_free(spare, count);
}

/*!
 * @brief With the loop held at a map after an empty pop, a reader of another
 *        window slides a done place and returns
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_map_holds_no_slide(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct reading opener;
    struct reading slider;
    unsigned int target;
    int sliding = 0;
    int eof = 0;
    int ret = 0;
    int rc;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[1]) != 0) {
        ret = 1;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0) {
        ret = 2;
    } else {
        /* The first read's quantum goes back before or after the replies
         * ahead take theirs: the opener's take must map. */
        free_spares(fake.server);
        target = hold_at(0, AFPC_POINT_QUANTUM_MAP, 0);

        if (start_read(&opener, &fake, forks[1], 0, QUANTUM) != 0) {
            let_go_held(0, 1);
            ret = 3;
        } else {
            if (await_count(&held, target) != 0) {
                ret = 4;
            } else if (start_read(&slider, &fake, forks[0], QUANTUM, QUANTUM)
                       != 0) {
                ret = 5;
            } else {
                rc = end_read(&slider, NULL, 0);
                sliding = rc == INT_MIN;

                if (rc != (int) QUANTUM) {
                    ret = 6;
                }
            }

            let_go_held(0, 1);

            if ((sliding && end_read(&slider, NULL, 0) == INT_MIN)
                    || (rc = end_read(&opener, NULL, 0)) == INT_MIN) {
                return ret ? ret : 7;
            }

            if (rc != (int) QUANTUM && ret == 0) {
                ret = 7;
            }
        }
    }

    if (ret == 0 && settle(&fake) != 0) {
        ret = 8;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 9;
    }

    return ret;
}

/*!
 * @brief A fresh mount's map that fails at a place's reply fails that place
 *        alone: the read goes as asked on the same connection
 *
 * The deferred sender waits before its acts, so the reader's place is the
 * one reply.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_map_reads_as_asked(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r;
    unsigned int generation;
    unsigned int taken;
    int ret = 0;
    int rc;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        generation = afp_server_connection_generation(fake.server);
        taken = counted(&quantum_takes);
        hold_acts(1);
        pthread_mutex_lock(&points_lock);
        failing_maps = 1;
        pthread_mutex_unlock(&points_lock);

        if (start_read(&r, &fake, fp, 0, QUANTUM) != 0) {
            ret = 2;
        } else if ((rc = end_read(&r, NULL, 0)) != (int) QUANTUM) {
            if (rc == INT_MIN) {
                hold_acts(0);
                return 3;
            }

            ret = 3;
        } else if (afp_server_connection_generation(fake.server) != generation
                   || counted(&quantum_takes) != taken + 1
                   || asked_at(&fake, 0) != 2) {
            ret = 4;
        }

        hold_acts(0);
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A reader that closed its window and waits to detach it leaves the
 *        window another read of the fork has opened again in the same entry
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_opened_again_outlives_a_late_detach(void)
{
    const uint64_t q = QUANTUM;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading late;
    unsigned int target;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 4 * q, q, &eof) != (int) q
               || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 2;
    } else {
        /* A read before the window's start closes it, then waits. */
        target = hold_at(0, AFPC_POINT_AHEAD_DETACH, 0);

        if (start_read(&late, &fake, fp, q, 4096) != 0) {
            let_go_held(0, 1);
            ret = 3;
        } else {
            if (await_count(&held, target) != 0) {
                ret = 4;
            } else if (read_check(&fake, fp, 8 * q, q, &eof) != (int) q
                       || fake.server->ahead_ring.made != 1
                       || !first_window_open(&fake) || settle(&fake) != 0) {
                ret = 5;
            }

            let_go_held(0, 1);

            if (end_read(&late, NULL, 0) != 4096 && ret == 0) {
                ret = 6;
            } else if (ret == 0
                       && (read_check(&fake, fp, 9 * q, q, &eof) != (int) q
                           || settle(&fake) != 0
                           || asked_at(&fake, 9 * q) != 1
                           || asked_at(&fake, 10 * q) != 1)) {
                ret = 7;
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A reply held aside past its window's close: the read waiting on it
 *        has its bytes, and with the fork idle the place's quantum is a spare
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_late_reply_in_a_closed_window_gives_its_quantum_back(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r;
    struct stat st;
    unsigned int waits;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0) {
        ret = 2;
    } else {
        /* The first ask the next read's reply brings, at four quanta */
        fake.hold = afpReadExt;
        fake.hold_aside = 1;

        if (read_check(&fake, fp, QUANTUM, QUANTUM, &eof) != (int) QUANTUM
                || afp_fake_server_wait_held(&fake) != 0
                || await_port(fake.server) != 0) {
            ret = 3;
        } else {
            waits = counted(&call_waits);

            if (start_read(&r, &fake, fp, 4 * QUANTUM, QUANTUM) != 0) {
                ret = 4;
            } else {
                dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "file", 0);
                fake.params_date = htonl(FILE_DATE + 1);

                if (await_count(&call_waits, waits + 1) != 0
                        || ml_getattr_fresh(&fake.volume, "/file", &st) != 0
                        || first_window_open(&fake)
                        || await_port(fake.server) != 0) {
                    ret = 5;
                }

                afp_fake_server_release(&fake);

                if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                    ret = 6;
                } else if (ret == 0 && (settle(&fake) != 0
                                        || spares_held(fake.server)
                                        != tally(&maps) - tally(&unmaps))) {
                    ret = 7;
                }
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*! @brief A stat on a thread of its own */
struct statting {
    struct afp_fake_server *fake;
    const char *path;
    int result;
    pthread_t thread;
};

/*!
 * @brief Run a struct statting's stat, fetched from the server
 *
 * @param[in,out] arg  the struct statting
 * @returns NULL
 */
static void *stat_apart(void *arg)
{
    struct statting *s = arg;
    struct stat st;
    s->result = ml_getattr_fresh(&s->fake->volume, s->path, &st);
    return NULL;
}

/* Two names cnid_by_name puts in one of the cache's 64 node-ID slots */
#define SLOT_NAME "/f"
#define SLOT_TWIN "/ag"

/*!
 * @brief A stat while another file's answer is taken: held aside, the other
 *        file written meanwhile, then let go
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] writer  a fork of the other file
 * @param[in]     date    the date the stat's reply carries
 * @returns 0, or -1 where a step fails
 */
static int stat_beside_an_answer(struct afp_fake_server *fake,
                                 struct afp_file_info *writer, uint32_t date)
{
    struct statting s = { .fake = fake, .path = SLOT_NAME, .result = -1 };
    int ret = 0;
    hold_aside(fake, afpGetFileDirParms);

    if (pthread_create(&s.thread, NULL, stat_apart, &s) != 0) {
        return -1;
    }

    if (afp_fake_server_wait_held(fake) != 0
            || ml_write(&fake->volume, "written", 7, 0, 0, writer) != 7) {
        ret = -1;
    }

    fake->params_date = htonl(date);
    afp_fake_server_release(fake);
    pthread_join(s.thread, NULL);
    return ret == 0 && s.result == 0 ? 0 : -1;
}

/*!
 * @brief A stat of another date closes the window, though a file in its slot
 *        changed meanwhile, and spares the window opened again on its values
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_beside_a_shared_slot_closes_the_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0) {
        ret = 1;
    } else {
        fake.cnid_by_name = 1;

        if (ml_open(&fake.volume, SLOT_NAME, O_RDONLY, &forks[0]) != 0
                || ml_open(&fake.volume, SLOT_TWIN, O_RDWR, &forks[1]) != 0
                || forks[0]->cnid % DIR_CACHE_CNID_SLOTS
                != forks[1]->cnid % DIR_CACHE_CNID_SLOTS
                || forks[0]->cnid == forks[1]->cnid) {
            ret = 2;
        } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof)
                   != (int) QUANTUM || settle(&fake) != 0) {
            ret = 3;
        } else if (stat_beside_an_answer(&fake, forks[1], FILE_DATE + 1) != 0
                   || first_window_open(&fake)) {
            ret = 4;
        } else if (read_check(&fake, forks[0], QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM || settle(&fake) != 0
                   || !first_window_open(&fake)) {
            ret = 5;
        } else if (stat_beside_an_answer(&fake, forks[1], FILE_DATE + 1) != 0
                   || !first_window_open(&fake)) {
            ret = 6;
        }
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief An opener held while an exchange runs whole opens under the fork's
 *        new node ID: on Netatalk the other name's, elsewhere none, no window
 *
 * @param[in] netatalk  1 for a Netatalk server
 * @returns 0, or the number of the step that failed
 */
static int utest_an_opener_beside_an_exchange_takes_its_new_node_id(
    int netatalk)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct reading r;
    unsigned int target;
    uint32_t other = 0;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0) {
        ret = 1;
    } else {
        fake.cnid_by_name = 1;
        fake.server->server_type = netatalk ? AFPC_SERVER_TYPE_NETATALK
                                   : AFPC_SERVER_TYPE_UNKNOWN;

        if (ml_open(&fake.volume, "/data", O_RDONLY, &forks[0]) != 0) {
            ret = 2;
        }
    }

    if (ret == 0) {
        target = hold_at(0, AFPC_POINT_AHEAD_OPEN, 0);

        if (start_read(&r, &fake, forks[0], 0, QUANTUM) != 0) {
            let_go_held(0, 1);
            ret = 3;
        } else {
            if (await_count(&held, target) != 0
                    || ml_exchange(&fake.volume, "/data", "/b") != 0) {
                ret = 4;
            } else if (ml_open(&fake.volume, "/b", O_RDWR, &forks[1]) != 0) {
                ret = 5;
            } else {
                other = forks[1]->cnid;
            }

            let_go_held(0, 1);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 6;
            }
        }
    }

    if (ret == 0 && !netatalk && (forks[0]->cnid != 0
                                  || rings_windows_taken(fake.server) != 0)) {
        ret = 7;
    } else if (ret == 0 && netatalk
               && (forks[0]->cnid != other || settle(&fake) != 0
                   || fake.server->ahead_ring.keys[0] != other
                   || ml_write(&fake.volume, "written", 7, QUANTUM, 0,
                               forks[1]) != 7
                   || first_window_open(&fake))) {
        ret = 8;
    } else if (ret == 0 && netatalk
               && (read_check(&fake, forks[0], QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM || settle(&fake) != 0
                   || asked_at(&fake, QUANTUM) != 2)) {
        ret = 9;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 10;
    }

    return ret;
}

/*!
 * @brief An exchange closes the windows of both its files, each with a node
 *        ID of its own
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_exchange_closes_both_files_windows(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0) {
        ret = 1;
    } else {
        fake.cnid_by_name = 1;

        if (ml_open(&fake.volume, "/data", O_RDONLY, &forks[0]) != 0
                || ml_open(&fake.volume, "/b", O_RDONLY, &forks[1]) != 0
                || forks[0]->cnid == forks[1]->cnid) {
            ret = 2;
        }
    }

    for (unsigned int i = 0; ret == 0 && i < 2; i++) {
        if (read_check(&fake, forks[i], 0, QUANTUM, &eof) != (int) QUANTUM
                || settle(&fake) != 0
                || !rings_window_open(rings_window(fake.server, i))) {
            ret = 3;
        }
    }

    if (ret == 0 && (ml_exchange(&fake.volume, "/data", "/b") != 0
                     || rings_window_open(rings_window(fake.server, 0))
                     || rings_window_open(rings_window(fake.server, 1)))) {
        ret = 4;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/* The file a listing of the volume's root names first, and its node ID */
#define LISTED_FILE "/e00001"
#define LISTED_CNID 1001U

/*!
 * @brief Start a read session whose file a listing of the root carries with
 *        its date and length
 *
 * @param[out] fake    the fake server
 * @param[in]  length  the file's length
 * @returns 0, or -1 where the session is not made
 */
static int start_listed(struct afp_fake_server *fake, uint32_t length)
{
    if (start_reading(fake, 4, 1, length) != 0) {
        return -1;
    }

    fake->params_cnid = LISTED_CNID;
    fake->listing_entries = 1;
    fake->listing_page = 10;
    fake->listing_counted = 1;
    fake->listing_lengths = 1;
    return 0;
}

/*!
 * @brief A listing's page that stores another date of a file closes its
 *        window
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_of_another_date_closes_the_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_listing l;
    int eof = 0;
    int ret = 0;
    memset(&l, 0, sizeof(l));

    if (start_listed(&fake, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, LISTED_FILE, O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 2;
    } else {
        fake.params_date = htonl(FILE_DATE + 1);

        if (ml_list_directory(&fake.volume, "/", &l) != 0 || l.count != 1) {
            ret = 3;
        } else if (first_window_open(&fake)) {
            ret = 4;
        }
    }

    afp_listing_free(&l);

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A window opened on a stat's record of a file cut below its open's
 *        length: a listing's page of the same values closes nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_cut_files_listing_closes_nothing(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_listing l;
    struct stat st;
    int eof = 0;
    int ret = 0;
    memset(&l, 0, sizeof(l));

    if (start_listed(&fake, 4 * QUANTUM) != 0
            || ml_open(&fake.volume, LISTED_FILE, O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        fake.data_length = QUANTUM;

        if (ml_getattr_fresh(&fake.volume, LISTED_FILE, &st) != 0
                || st.st_size != QUANTUM) {
            ret = 2;
        } else if (read_check(&fake, fp, 0, 16384, &eof) != 16384
                   || settle(&fake) != 0 || !first_window_open(&fake)) {
            ret = 3;
        } else if (ml_list_directory(&fake.volume, "/", &l) != 0
                   || l.count != 1 || !first_window_open(&fake)
                   || asked_at(&fake, 0) != 1) {
            ret = 4;
        }
    }

    afp_listing_free(&l);

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*! @brief A fork's close on a thread of its own */
struct closing {
    struct afp_volume *volume;
    struct afp_file_info *fp;
    int done;       /*!< whether it has returned, under the points' lock */
    pthread_t thread;
};

/*!
 * @brief Run a struct closing's close, then tell the case it has returned
 *
 * @param[in,out] arg  the struct closing
 * @returns NULL
 */
static void *close_apart(void *arg)
{
    struct closing *c = arg;
    ml_close(c->volume, c->fp);
    pthread_mutex_lock(&points_lock);
    c->done = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief Wait until a close on its own thread has returned, then join it
 *
 * @param[in,out] c  the close
 * @returns 0, or -1 at the dead wait, the thread left unjoined
 */
static int end_close(struct closing *c)
{
    struct timespec dead;
    int waited = 0;
    int done;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!c->done && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    done = c->done;
    pthread_mutex_unlock(&points_lock);

    if (!done) {
        return -1;
    }

    pthread_join(c->thread, NULL);
    return 0;
}

/*!
 * @brief A closed window's quantum goes back only once its give-up returns:
 *        the close waits in it, the loop held in the pass, with none back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_quantum_goes_back_after_its_give_up(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct closing c;
    unsigned int target;
    unsigned int waits;
    unsigned int spares;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0) {
        ret = 2;
    } else {
        /* The pass of the first ask the next read brings, which takes the
         * quantum its slide gives back */
        spares = spares_held(fake.server);
        target = hold_at(0, AFPC_POINT_READ_PASS, 0);
        waits = counted(&pass_waits);
        c.volume = &fake.volume;
        c.fp = fp;
        c.done = 0;

        /* The deferred sender's ask ends before the close, whose give-up then
         * meets the held place first and waits before it gives a quantum. */
        if (read_check(&fake, fp, QUANTUM, QUANTUM, &eof) != (int) QUANTUM
                || await_count(&held, target) != 0
                || await_port(fake.server) != 0) {
            ret = 3;
        } else if (pthread_create(&c.thread, NULL, close_apart, &c) != 0) {
            ret = 4;
        } else {
            if (await_count(&pass_waits, waits + 1) != 0
                    || spares_held(fake.server) != spares) {
                ret = 5;
            }

            let_go_held(0, 1);

            if (end_close(&c) != 0) {
                /* A close that never returned holds the session. */
                return ret ? ret : 6;
            }

            fork_record_put(fp);
            fp = NULL;

            if (ret == 0 && spares_held(fake.server)
                    != tally(&maps) - tally(&unmaps)) {
                ret = 6;
            }
        }
    }

    let_go_held(0, 1);

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A reader whose own send meets the window's close gives the done
 *        places back to the spare list before it waits for its reply
 *
 * The case holds the window's lock from before the send's end until after
 * the close, so the reader's claim ends in the closed window.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_during_a_readers_send_frees_before_its_wait(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_window *w;
    struct reading r;
    unsigned int target;
    unsigned int waits;
    unsigned int spares;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0 || !fp->window) {
        ret = 2;
    } else {
        /* The read at the window's next offset claims and sends its own */
        w = fp->window;
        spares = spares_held(fake.server);
        hold_aside(&fake, afpReadExt);
        target = hold_at(0, AFPC_POINT_AHEAD_SEND, 0);

        if (start_read(&r, &fake, fp, 4 * QUANTUM, QUANTUM) != 0) {
            ret = 3;
        } else {
            if (await_count(&held, target) != 0) {
                ret = 4;
            }

            pthread_mutex_lock(&w->lock);
            let_go_held(0, 1);

            if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
                ret = 5;
            }

            rings_close(w, NULL, 0);
            waits = counted(&call_waits);
            pthread_mutex_unlock(&w->lock);

            /* The three done places' quanta, given back before the wait */
            if (ret == 0 && (await_count(&call_waits, waits + 1) != 0
                             || spares_held(fake.server) != spares + 3)) {
                ret = 6;
            }

            afp_fake_server_release(&fake);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 7;
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief Connect to a listening fake server whose file holds each offset's
 *        byte, attach its volume with a mount's readahead, and open the file
 *
 * @param[out] fake       the fake server
 * @param[in]  readahead  the mount's readahead
 * @param[out] volume     receives the volume
 * @param[out] fp         receives the fork
 * @returns the server, or NULL where a step fails
 */
static struct afp_server *mount_reading(struct afp_fake_server *fake,
                                        unsigned int readahead,
                                        struct afp_volume **volume,
                                        struct afp_file_info **fp)
{
    struct afp_server *server;
    memset(fake, 0, sizeof(*fake));
    fake->status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;
    fake->read_file = 1;
    fake->read_pattern = 1;
    fake->file_params = 1;
    fake->data_length = 8 * QUANTUM;
    fake->params_cnid = FILE_CNID;
    fake->params_date = htonl(FILE_DATE);
    fake->session_quantum = QUANTUM;

    if (afp_fake_server_listen(fake) != 0) {
        return NULL;
    }

    server = afp_fake_server_mount(fake, readahead, 0, 1, "/file", volume,
                                   fp);

    if (!server) {
        afp_fake_server_stop_listening(fake);
    }

    return server;
}

/*!
 * @brief Close a listening session's fork, end the session and stop the fake
 *        server
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] server  the session's server
 * @param[in,out] volume  its volume
 * @param[in,out] fp      the fork
 */
static void unmount_reading(struct afp_fake_server *fake,
                            struct afp_server *server,
                            struct afp_volume *volume,
                            struct afp_file_info *fp)
{
    let_go_held(0, 1);
    let_go_held(1, 1);
    let_go_held(2, 1);
    afp_fake_server_release(fake);
    ml_close(volume, fp);
    fork_record_put(fp);
    afp_logout(server);
    afp_server_remove(server);
    afp_fake_server_stop_listening(fake);
}

/*!
 * @brief A fork a new session forgot reads none of its window's done places:
 *        EIO, with no FPReadExt of the old fork
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_forgotten_fork_reads_none_of_its_window(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int stored;
    unsigned int asked;
    int eof = 0;
    int ret = 0;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || settle_server(server) != 0 || !window_open(server)) {
        ret = 2;
    } else {
        stored = counted(&end_stores);
        /* The server refuses a token it did not give. */
        server->token.data[0] ^= 1;
        afp_fake_server_refuse(&fake, afpOpenVol);
        afp_fake_server_drop(&fake);

        if (await_count(&end_stores, stored + 1) != 0) {
            ret = 3;
        } else if (afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0
                   || fp->forkid != 0) {
            ret = 4;
        } else {
            asked = afp_fake_server_count(&fake, afpReadExt);

            if (read_bytes(volume, fp, QUANTUM, QUANTUM, &eof) != -EIO
                    || afp_fake_server_count(&fake, afpReadExt) != asked) {
                ret = 5;
            }
        }
    }

    /* The failed reopen's FPLogout may still be on its way. */
    afp_fake_server_refuse(&fake, 0);
    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A window a reconnect closed, its fork idle with done places, has its
 *        quanta back on the spare list one port wake after the close
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reconnects_close_gives_the_quanta_back(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int stored;
    int eof = 0;
    int ret = 0;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || settle_server(server) != 0
            || spares_held(server) == tally(&maps) - tally(&unmaps)) {
        ret = 2;
    } else {
        stored = counted(&end_stores);
        afp_fake_server_drop(&fake);

        if (await_count(&end_stores, stored + 1) != 0
                || afp_server_reconnect(server, mesg, &len, sizeof(mesg))
                != 0) {
            ret = 3;
        } else if (window_open(server) || await_port(server) != 0
                   || spares_held(server) != tally(&maps) - tally(&unmaps)) {
            ret = 4;
        }
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A reader whose own send is refused in the end's gap reads as asked:
 *        that send waits through the gap and has the next connection's bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_in_the_ends_gap_waits_for_the_next_connection(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct reading r;
    unsigned int target;
    unsigned int waits;
    int eof = 0;
    int ret = 0;

    /* Eight places, so the read at six quanta claims its own */
    if ((server = mount_reading(&fake, 8, &volume, &fp)) == NULL) {
        return 1;
    }

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || settle_server(server) != 0) {
        ret = 2;
    } else {
        target = hold_at(0, AFPC_POINT_END_RING, 0);
        waits = counted(&reconnect_waits);
        afp_fake_server_drop(&fake);

        if (await_count(&held, target) != 0) {
            ret = 3;
        } else if (start_read_on(&r, volume, fp, 6 * QUANTUM, QUANTUM) != 0) {
            ret = 4;
        } else {
            if (await_count(&reconnect_waits, waits + 1) != 0) {
                ret = 5;
            }

            let_go_held(0, 1);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 6;
            } else if (ret == 0 && asked_at(&fake, 6 * QUANTUM) != 1) {
                ret = 7;
            }
        }
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A read whose place a connection's end failed goes as asked, waits
 *        for the end's store and has the reconnect's bytes, not EIO
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_place_an_end_failed_reads_from_the_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct reading r;
    unsigned int target;
    unsigned int waits;
    int eof = 0;
    int ret = 0;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || settle_server(server) != 0) {
        ret = 2;
    } else {
        /* The ask the next read's slide brings, of the place at five quanta */
        fake.hold = afpReadExt;

        if (read_bytes(volume, fp, QUANTUM, QUANTUM, &eof) != (int) QUANTUM
                || afp_fake_server_wait_held(&fake) != 0) {
            ret = 3;
        } else {
            waits = counted(&call_waits);

            if (start_read_on(&r, volume, fp, 5 * QUANTUM, QUANTUM) != 0) {
                ret = 4;
            } else {
                if (await_count(&call_waits, waits + 1) != 0) {
                    ret = 5;
                } else {
                    target = hold_at(0, AFPC_POINT_END_RING, 0);
                    waits = counted(&reconnect_waits);
                    afp_fake_server_drop(&fake);
                    afp_fake_server_release(&fake);

                    if (await_count(&held, target) != 0
                            || await_count(&reconnect_waits, waits + 1) != 0) {
                        ret = 6;
                    }
                }

                let_go_held(0, 1);

                if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                    ret = 7;
                }
            }
        }
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief After the expiry the read waiting on a place fails with EIO, and the
 *        next read of that range reconnects and has the server's bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_expired_place_fails_its_read(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct reading r;
    unsigned int waits;
    int eof = 0;
    int ret = 0;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || settle_server(server) != 0) {
        ret = 2;
    } else {
        fake.hold = afpReadExt;

        if (read_bytes(volume, fp, QUANTUM, QUANTUM, &eof) != (int) QUANTUM
                || afp_fake_server_wait_held(&fake) != 0) {
            ret = 3;
        } else {
            waits = counted(&call_waits);

            if (start_read_on(&r, volume, fp, 5 * QUANTUM, QUANTUM) != 0) {
                ret = 4;
            } else {
                if (await_count(&call_waits, waits + 1) != 0) {
                    ret = 5;
                }

                ring_backdate(server, DSI_REPLY_WAIT);
                signal_main_thread();

                if (end_read(&r, NULL, 0) != -EIO && ret == 0) {
                    ret = 6;
                }

                afp_fake_server_release(&fake);

                if (ret == 0
                        && read_bytes(volume, fp, 5 * QUANTUM, QUANTUM, &eof)
                        != (int) QUANTUM) {
                    ret = 7;
                }
            }
        }
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief After the expiry a read across two places fails with EIO, its second
 *        place's send refused after the first's wait
 *
 * The fake server holds the first place's ask; the deferred sender waits
 * before its send of the second.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_expired_place_fails_a_read_across_two(void)
{
    const uint64_t at = 4 * QUANTUM + QUANTUM / 2;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct reading r;
    unsigned int target;
    unsigned int waits;
    unsigned int claims;
    int eof = 0;
    int ret = 0;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || settle_server(server) != 0) {
        ret = 2;
    } else {
        /* The next read's reply asks the places at four and five quanta */
        fake.hold = afpReadExt;
        target = hold_at(0, AFPC_POINT_AHEAD_SEND, 1);

        if (read_bytes(volume, fp, QUANTUM, QUANTUM, &eof) != (int) QUANTUM
                || afp_fake_server_wait_held(&fake) != 0
                || await_count(&held, target) != 0) {
            ret = 3;
        } else {
            waits = counted(&call_waits);
            claims = counted(&claim_waits);

            if (start_read_on(&r, volume, fp, at, QUANTUM) != 0) {
                ret = 4;
            } else {
                if (await_count(&call_waits, waits + 1) != 0) {
                    ret = 5;
                }

                ring_backdate(server, DSI_REPLY_WAIT);
                signal_main_thread();

                if (ret == 0 && await_count(&claim_waits, claims + 1) != 0) {
                    ret = 6;
                }

                let_go_held(0, 1);
                afp_fake_server_release(&fake);

                if (end_read(&r, NULL, 0) != -EIO && ret == 0) {
                    ret = 7;
                } else if (ret == 0 && read_bytes(volume, fp, at, QUANTUM,
                                                  &eof) != (int) QUANTUM) {
                    ret = 8;
                }
            }
        }
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A place whose reply its connection's end cut short gives the read
 *        none of its bytes: the read goes as asked on the next connection
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_place_cut_mid_reply_gives_none_of_its_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    unsigned int stored;
    int eof = 0;
    int ret = 0;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    /* The window's second ask, its place at a quantum, cut after half */
    fake.read_cut = QUANTUM / 2;
    fake.read_cut_skip = 1;
    stored = counted(&end_stores);

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || await_count(&end_stores, stored + 1) != 0) {
        ret = 2;
    } else if (read_bytes(volume, fp, QUANTUM, QUANTUM / 4, &eof)
               != (int)(QUANTUM / 4) || asked_at(&fake, QUANTUM) != 2) {
        ret = 3;
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*! @brief A write, or the server's status text, on a thread of its own */
struct beside {
    struct afp_fake_server *fake;
    struct afp_file_info *fp;   /*!< the fork it writes, or NULL */
    char text[8192];            /*!< the status text */
    int result;                 /*!< its answer, under the points' lock */
    unsigned int done;          /*!< whether it returned, under that lock */
    int started;
    pthread_t thread;
};

/*!
 * @brief Make a struct beside's write or take its status text, then tell the
 *        case it has returned
 *
 * @param[in,out] arg  the struct beside
 * @returns NULL
 */
static void *call_beside(void *arg)
{
    struct beside *b = arg;
    int len = sizeof(b->text);
    int result = b->fp ? ml_write(&b->fake->volume, "written", 7,
                                  (off_t)(8 * QUANTUM + 7), 0, b->fp)
                 : afp_status_server(b->fake->server, b->text, &len);
    pthread_mutex_lock(&points_lock);
    b->result = result;
    b->done = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief Start a write, or the status text, on a thread of its own
 *
 * @param[out]    b     the call
 * @param[in,out] fake  the fake server
 * @param[in,out] fp    the fork to write, or NULL for the status text
 * @returns 0, or -1 where the thread is not made
 */
static int start_beside(struct beside *b, struct afp_fake_server *fake,
                        struct afp_file_info *fp)
{
    b->fake = fake;
    b->fp = fp;
    b->done = 0;
    b->started = pthread_create(&b->thread, NULL, call_beside, b) == 0;
    return b->started ? 0 : -1;
}

/*!
 * @brief Wait for a call started beside the holds to return, and join it
 *
 * @param[in,out] b  the call
 * @returns its answer, or INT_MIN where it was not started or has not
 *          returned
 */
static int end_beside(struct beside *b)
{
    if (!b->started || await_count(&b->done, 1) != 0) {
        return INT_MIN;
    }

    pthread_join(b->thread, NULL);
    b->started = 0;
    return b->result;
}

/*!
 * @brief A status taken while a test point holds a window's lock and a fork's
 *        send turn returns, and counts both rings' entries
 *
 * The deferred sender is held in its act, under the window's lock; a fork's
 * second write under its turn, its first write having taken its entry.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_status_beside_a_held_window_and_turn_returns(void)
{
    struct sockaddr_in sin = { .sin_family = AF_INET };
    struct addrinfo ai = {
        .ai_family = AF_INET,
        .ai_addrlen = sizeof(sin),
        .ai_addr = (struct sockaddr *) &sin,
    };
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct beside writer = { .started = 0 };
    struct beside status = { .started = 0 };
    struct dsi_post *post;
    unsigned int target;
    int wrote;
    int eof = 0;
    int ret = start_session(&fake, 4, 4, 1, 8 * QUANTUM);
    /* A fork writes behind only on a mount that takes no byte-range lock. */
    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;

    if (ret != 0 || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &forks[1]) != 0) {
        ret = 1;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof) != (int) QUANTUM
               || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 2;
    } else {
        /* No reader needs the window's lock once its read has returned. */
        target = hold_at(0, AFPC_POINT_AHEAD_ASK, 0);
        hold_at(1, AFPC_POINT_BEHIND_HELD, 1);
        post = &rings_window(fake.server, 0)->post;
        afpc_dsi_post_queue(fake.server, &post, 1);

        if (await_count(&held, target) != 0
                || ml_write(&fake.volume, "written", 7, (off_t)(8 * QUANTUM),
                            0, forks[1]) != 7) {
            ret = 3;
        } else if (start_beside(&writer, &fake, forks[1]) != 0
                   || await_count(&held, target + 1) != 0) {
            ret = 4;
        } else {
            fake.server->used_address = &ai;

            if (start_beside(&status, &fake, NULL) != 0
                    || await_count(&status.done, 1) != 0) {
                ret = 5;
            } else if (!strstr(status.text, "    read-ahead windows: 1 taken, "
                               "1 made\n    write-behind entries: 1 taken, "
                               "1 made\n")) {
                ret = 6;
            }
        }

        let_go_held(1, 1);
        let_go_held(0, 1);
        wrote = end_beside(&writer);
        end_beside(&status);

        if (writer.started || status.started) {
            /* A call that never returned holds the session. */
            return ret ? ret : 7;
        }

        fake.server->used_address = NULL;

        if (ret == 0 && wrote != 7) {
            ret = 7;
        }
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief Whether the fake server was asked for a byte of the file twice
 *
 * @param[in] fake  the fake server
 * @returns 1 where two FPReadExt overlap or its record has filled, else 0
 */
static int asked_twice(struct afp_fake_server *fake)
{
    uint64_t starts[64];
    uint64_t ends[64];
    unsigned int n = 0;
    int twice;
    pthread_mutex_lock(&fake->lock);
    twice = fake->ncommands >= sizeof(fake->commands);

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        uint64_t at;
        uint64_t size;

        if (fake->commands[i] != afpReadExt) {
            continue;
        }

        memcpy(&at, fake->requests[i] + 4, sizeof(at));
        memcpy(&size, fake->requests[i] + 12, sizeof(size));
        at = ntoh64(at);
        size = ntoh64(size);

        for (unsigned int k = 0; k < n; k++) {
            twice |= at < ends[k] && starts[k] < at + size;
        }

        starts[n] = at;
        ends[n++] = at + size;
    }

    pthread_mutex_unlock(&fake->lock);
    return twice;
}

/*!
 * @brief The bytes asked by the nth FPReadExt the fake server recorded
 *
 * @param[in] fake  the fake server
 * @param[in] nth   its count from 0
 * @returns the count of bytes, or UINT64_MAX where the record holds fewer
 */
static uint64_t asked_size(struct afp_fake_server *fake, unsigned int nth)
{
    uint64_t size = UINT64_MAX;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands && size == UINT64_MAX; i++) {
        if (fake->commands[i] == afpReadExt && nth-- == 0) {
            memcpy(&size, fake->requests[i] + 12, sizeof(size));
            size = ntoh64(size);
        }
    }

    pthread_mutex_unlock(&fake->lock);
    return size;
}

/*!
 * @brief Have the fake server refuse one FPReadExt of a running session
 *
 * @param[in,out] fake     the fake server
 * @param[in]     skip     the FPReadExt answered before it
 * @param[in]     refusal  its answer, kFPAccessDenied where 0
 */
static void refuse_a_read(struct afp_fake_server *fake, uint8_t skip,
                          int32_t refusal)
{
    pthread_mutex_lock(&fake->lock);
    fake->refuse = afpReadExt;
    fake->refuse_skip = skip;
    fake->refuse_seen = 0;
    fake->refusal = refusal;
    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief A window's requests are quanta, from the read that opens it: the
 *        third read of 32 KiB, after 64 KiB in a row
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_windows_requests_are_quanta(void)
{
    const uint32_t length = 16 * QUANTUM;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, length) != 0) {
        return 1;
    }

    fake.server->quantum = 8 * QUANTUM;

    if (ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (uint64_t at = 0; ret == 0 && at < 12 * QUANTUM / 2; at += QUANTUM / 2) {
        if (read_check(&fake, fp, at, QUANTUM / 2, &eof) != (int)(QUANTUM / 2)) {
            ret = 3;
        }
    }

    if (ret == 0 && settle(&fake) != 0) {
        ret = 4;
    } else if (ret == 0 && asked_size(&fake, 2) != 8 * QUANTUM) {
        ret = 5;
    } else if (ret == 0 && (read_asks(&fake, &upto, &most) != 4
                            || asked_at(&fake, QUANTUM) != 1
                            || most != 8 * QUANTUM || upto != length + 1)) {
        /* The two reads before it, the quantum, and the rest with a byte. */
        ret = 6;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief Each reply a reader reads lets its window ask two more quanta at
 *        the next read
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_each_reply_read_asks_two_more_quanta(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 16, 1, 32 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    /* The opening's four, then at each read two for the reply before it */
    for (unsigned int i = 0; ret == 0 && i < 6; i++) {
        unsigned int asked = 2 * i + 4;

        if (read_check(&fake, fp, i * QUANTUM, QUANTUM, &eof)
                != (int) QUANTUM || settle(&fake) != 0) {
            ret = 2;
        } else if (read_asks(&fake, &upto, &most) != asked
                   || asked_at(&fake, 0) != 1 || most != QUANTUM
                   || upto != asked * QUANTUM) {
            ret = 10 + (int) i;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 3;
    }

    return ret;
}

/*!
 * @brief A window asks for more as its replies are read, not its reads: each
 *        reply holds two reads, the second earning no more quanta
 *
 * @param[in] reads  the reads of 64 KiB in a row, 3 or 4
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_grows_by_the_replies_read(unsigned int reads)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 16, 1, 32 * QUANTUM) != 0) {
        return 1;
    }

    fake.server->quantum = 2 * QUANTUM;

    if (ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (unsigned int i = 0; ret == 0 && i < reads; i++) {
        if (read_check(&fake, fp, i * QUANTUM, QUANTUM, &eof)
                != (int) QUANTUM) {
            ret = 3;
        }
    }

    /* The opening's four, two for reply 0's at the second read, and two for
     * reply 1's at a fourth */
    if (ret == 0 && settle(&fake) != 0) {
        ret = 4;
    } else if (ret == 0 && afp_fake_server_count(&fake, afpReadExt)
               != (reads < 4 ? 6U : 8U)) {
        ret = 5;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A read of 64 KiB opens a window at once, wherever it starts
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_large_read_opens_a_window(void)
{
    const uint64_t at = 4 * QUANTUM;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0) {
        return 1;
    }

    fake.server->quantum = 8 * QUANTUM;

    if (ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 2;
    } else if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
        ret = 3;
    } else if (settle(&fake) != 0 || read_asks(&fake, &upto, &most) != 2
               || asked_at(&fake, at) != 1 || most != 8 * QUANTUM) {
        /* Two requests reach the end, the first a quantum holding the read. */
        ret = 4;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A read that reaches the length the mount showed opens no window: its
 *        request is the caller's, not a window's length and a byte
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_of_a_whole_file_opens_no_window(void)
{
    const uint32_t length = 40000;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, length) != 0
            || ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) length) {
        ret = 2;
    } else if (settle(&fake) != 0 || read_asks(&fake, &upto, &most) != 1
               || most != QUANTUM) {
        ret = 3;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A length of 2^64 - 1 from the stat and the open, past every off_t,
 *        opens no window: each read of 64 KiB goes as asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_length_past_off_t_opens_no_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0) {
        ret = 1;
    } else {
        fake.answered_length = UINT64_MAX;

        if (ml_getattr(&fake.volume, "/file", &st) != 0
                || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
            ret = 1;
        }
    }

    for (uint64_t at = 0; ret == 0 && at < 2 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    if (ret == 0 && (settle(&fake) != 0
                     || read_asks(&fake, &upto, &most) != 2 || most != QUANTUM
                     || fake.server->ahead_ring.made != 0)) {
        ret = 3;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A window's last request reaches one byte past the length shown, and
 *        the read there answers the file's rest and its end
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_ends_at_the_length_shown(void)
{
    const uint32_t length = 3 * QUANTUM + 1000;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, length) != 0
            || ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    for (uint64_t at = 0; ret == 0 && at < 3 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    if (ret == 0 && (settle(&fake) != 0 || asked_at(&fake, 3 * QUANTUM) != 1)) {
        ret = 3;
    } else if (ret == 0 && (read_check(&fake, fp, 3 * QUANTUM, QUANTUM, &eof)
                            != 1000 || !eof)) {
        ret = 4;
    } else if (ret == 0 && (settle(&fake) != 0 || ring_out(fake.server) != 0)) {
        ret = 5;
    } else if (ret == 0 && (read_asks(&fake, &upto, &most) != 4
                            || asked_at(&fake, 3 * QUANTUM) != 1
                            || upto != length + 1)) {
        ret = 6;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A window serves reads smaller than the ones it asked for, no byte
 *        asked twice
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_serves_smaller_reads(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    for (uint64_t at = 0; ret == 0 && at < 8 * QUANTUM; at += QUANTUM / 2) {
        if (read_check(&fake, fp, at, QUANTUM / 2, &eof) != (int)(QUANTUM / 2)) {
            ret = 2;
        }
    }

    if (ret == 0 && settle(&fake) != 0) {
        ret = 3;
    } else if (ret == 0 && asked_twice(&fake)) {
        ret = 4;
    } else if (ret == 0 && (read_asks(&fake, &upto, &most) == UINT_MAX
                            || most != QUANTUM)) {
        /* The reads are half quanta: a request of a quantum is the window's. */
        ret = 5;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A range read twice keeps its request in the window, as the kernel
 *        asks again for pages it dropped
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_range_read_twice_keeps_its_request(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    /* The second quarter of the window's quantum at 128 KiB, read twice */
    for (uint64_t at = 0; ret == 0 && at < 8 * QUANTUM; at += QUANTUM / 4) {
        if (read_check(&fake, fp, at, QUANTUM / 4, &eof) != (int)(QUANTUM / 4)
                || (at == 2 * QUANTUM + QUANTUM / 4
                    && read_check(&fake, fp, at, QUANTUM / 4, &eof)
                    != (int)(QUANTUM / 4))) {
            ret = 2;
        }
    }

    if (ret == 0 && (settle(&fake) != 0 || asked_twice(&fake))) {
        ret = 3;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A window's reads ask for the server's quantum, a mebibyte and seven
 *        pages, as Netatalk grows it for a link
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_windows_reads_ask_for_the_quantum(void)
{
    const uint32_t quantum = 1077248;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 3 * 1048576) != 0) {
        return 1;
    }

    fake.server->quantum = quantum;

    if (ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (uint64_t at = 0; ret == 0 && at < 2 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 3;
        }
    }

    /* Three places reach the file's end and a byte; the reads alone, four. */
    if (ret == 0 && read_check(&fake, fp, 2 * QUANTUM, 2 * 1048576, &eof)
            != 2 * 1048576) {
        ret = 4;
    } else if (ret == 0 && (settle(&fake) != 0
                            || read_asks(&fake, &upto, &most) != 3
                            || most != quantum || upto != 3 * 1048576 + 1)) {
        ret = 5;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A window's reads ask for no more than the quantum of the moment,
 *        half the one the fork opened under
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_asks_for_the_quantum_of_the_moment(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        fake.server->quantum = QUANTUM / 2;
    }

    for (uint64_t at = 0; ret == 0 && at < 3 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    /* Its places of half a quantum, asked ahead past the reads */
    if (ret == 0 && (settle(&fake) != 0
                     || read_asks(&fake, &upto, &most) == UINT_MAX
                     || most != QUANTUM / 2 || upto <= 3 * QUANTUM)) {
        ret = 3;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A window of one keeps one quantum on its way: the fifth read of
 *        16 KiB opens it, and each slide asks the next
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_of_one_keeps_one_quantum_on_its_way(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 1, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    for (uint64_t at = 0; ret == 0 && at < 16 * 16384; at += 16384) {
        if (read_check(&fake, fp, at, 16384, &eof) != 16384) {
            ret = 2;
        }
    }

    /* Four reads as asked, then a quantum at 64, 128, 192 and 256 KiB */
    if (ret == 0 && (settle(&fake) != 0
                     || read_asks(&fake, &upto, &most) != 8
                     || asked_at(&fake, 4 * 16384) != 1 || most != QUANTUM
                     || upto != 5 * QUANTUM)) {
        ret = 3;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A mount set to the most reads keeps that many on their way, every
 *        place asked while the reader's own reply is held
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_most_reads_are_kept_on_their_way(void)
{
    const uint32_t small = 4096;
    const uint32_t length = 100 * small;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r = { .done = 0 };
    struct stat st;
    uint64_t out = 0;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, AFP_READAHEAD_MAX, AFP_PREFETCH_MAX, length)
            != 0) {
        return 1;
    }

    fake.server->quantum = small;

    if (ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0
            || settle(&fake) != 0) {
        ret = 2;
    } else {
        /* The reader posts after its own send: the act is the take's next */
        unsigned int idle = counted(&takes);
        hold_aside(&fake, afpReadExt);

        if (start_read(&r, &fake, fp, 0, small) != 0) {
            ret = 3;
        } else {
            if (afp_fake_server_wait_held(&fake) != 0
                    || await_count(&takes, idle + 1) != 0
                    || settle(&fake) != 0) {
                ret = 4;
            } else {
                pthread_mutex_lock(&fake.server->send_mutex);
                out = fake.server->stats.commands[afpReadExt];
                pthread_mutex_unlock(&fake.server->send_mutex);
            }

            afp_fake_server_release(&fake);

            if (end_read(&r, NULL, 0) != (int) small && ret == 0) {
                ret = 5;
            }
        }
    }

    /* The first read's places fill the count. */
    if (ret == 0 && out != AFP_READAHEAD_MAX) {
        ret = 6;
    }

    for (uint64_t at = small; ret == 0 && at < length; at += small) {
        if (read_check(&fake, fp, at, small, &eof) != (int) small) {
            ret = 7;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A program that reads the start of a file asks for no more: the
 *        kernel's 16 KiB, then 32 KiB twice, each as asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_reading_the_start_asks_for_no_more(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, 16384, &eof) != 16384
               || read_check(&fake, fp, 16384, 32768, &eof) != 32768
               || read_check(&fake, fp, 49152, 32768, &eof) != 32768) {
        ret = 2;
    } else if (settle(&fake) != 0 || read_asks(&fake, &upto, &most) != 3
               || asked_size(&fake, 2) != 32768) {
        /* The third request asks for the read's 32 KiB, not for a quantum. */
        ret = 3;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}

#if O_DIRECT
/*!
 * @brief A fork opened with O_DIRECT reads as it is asked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_direct_reads_read_no_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY | O_DIRECT, &fp) != 0) {
        ret = 1;
    }

    for (uint64_t at = 0; ret == 0 && at < 4 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    if (ret == 0 && (settle(&fake) != 0
                     || read_asks(&fake, &upto, &most) != 4)) {
        ret = 3;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}
#endif

/*!
 * @brief A read at the end a window's reads saw asks the server again, and
 *        finds the bytes the file has grown by
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_at_the_end_asks_the_server(void)
{
    const uint32_t length = 3 * QUANTUM - 1000;
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int at_end = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, length) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
               || read_check(&fake, fp, QUANTUM, QUANTUM, &eof)
               != (int) QUANTUM) {
        ret = 2;
    } else if (read_check(&fake, fp, 2 * QUANTUM, QUANTUM, &eof)
               != (int)(QUANTUM - 1000) || !eof
               || read_check(&fake, fp, length, QUANTUM, &at_end) != 0
               || !at_end) {
        ret = 3;
    } else {
        fake.data_length = 4 * QUANTUM;

        if (read_check(&fake, fp, length, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 4;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A quantum the server refuses ahead is the reader's to ask for: the
 *        refusal stands for a lock on part of it, not on its first 4 KiB
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_quantum_is_the_readers(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        /* The fourth FPReadExt is the window's at three quanta. */
        refuse_a_read(&fake, 3, kFPLockErr);
    }

    for (uint64_t at = 0; ret == 0 && at < 3 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    if (ret == 0 && (read_check(&fake, fp, 3 * QUANTUM, 4096, &eof) != 4096
                     || settle(&fake) != 0
                     || asked_at(&fake, 3 * QUANTUM) != 2)) {
        ret = 3;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 4;
    }

    return ret;
}

/*!
 * @brief A read after a failed read of the caller's own opens no window, as
 *        the failure starts its run again: reads of 32 KiB
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_after_one_that_failed_opens_no_window(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    char buf[QUANTUM / 2];
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        /* The first read is answered, the second refused. */
        refuse_a_read(&fake, 1, 0);
    }

    if (ret == 0 && read_check(&fake, fp, 0, QUANTUM / 2, &eof)
            != (int)(QUANTUM / 2)) {
        ret = 2;
    } else if (ret == 0 && ml_read(&fake.volume, buf, sizeof(buf),
                                   QUANTUM / 2, fp, &eof) >= 0) {
        ret = 3;
    } else if (ret == 0 && read_check(&fake, fp, QUANTUM, QUANTUM / 2, &eof)
               != (int)(QUANTUM / 2)) {
        ret = 4;
    } else if (ret == 0 && (settle(&fake) != 0 || ring_out(fake.server) != 0
                            || asked_at(&fake, 2 * QUANTUM) != 0)) {
        ret = 5;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/* What another client did to the file a window is open on, */
#define CHANGED 1
#define RESIZED 2
/* and how the reader's mount comes to store it, where not by a fresh stat */
#define LISTED 1
#define SPELLED 2
#define AWAY 3

/*!
 * @brief A store of another client's date or length closes the file's window
 *        by node ID, of the same values none, with no request of its own
 *
 * @param[in] changed  CHANGED, RESIZED, or 0 for none
 * @param[in] look     0, LISTED, SPELLED or AWAY
 * @returns 0, or the number of the step that failed
 */
static int utest_the_window_follows_the_file(int changed, int look)
{
    const char *path = look == LISTED ? LISTED_FILE : "/file";
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_listing l;
    struct stat st;
    int eof = 0;
    int ret = 0;
    memset(&l, 0, sizeof(l));

    if ((look == LISTED ? start_listed(&fake, 16 * QUANTUM)
            : start_reading(&fake, 4, 1, 16 * QUANTUM)) != 0) {
        return 1;
    }

    pthread_mutex_lock(&fake.lock);
    fake.cnid_by_name = look == SPELLED;
    pthread_mutex_unlock(&fake.lock);

    if (ml_getattr(&fake.volume, path, &st) != 0
            || ml_open(&fake.volume, path, O_RDONLY, &fp) != 0) {
        ret = 2;
    }

    for (uint64_t at = 0; ret == 0 && at < 4 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 3;
        }
    }

    if (ret == 0 && (settle(&fake) != 0 || asked_at(&fake, 4 * QUANTUM) != 1
                     || asked_at(&fake, 5 * QUANTUM) != 1)) {
        ret = 4;
    } else if (ret == 0) {
        if (changed == CHANGED) {
            fake.params_date = htonl(FILE_DATE + 5);
        } else if (changed == RESIZED) {
            fake.data_length = 15 * QUANTUM;
        }

        if (look == LISTED) {
            ret = ml_list_directory(&fake.volume, "/", &l) != 0 || l.count != 1
                  ? 5 : 0;
        } else if (look == AWAY) {
            dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "file", 0);
            ret = ml_getattr(&fake.volume, path, &st) != 0 ? 5 : 0;
        } else {
            ret = ml_getattr_fresh(&fake.volume,
                                   look == SPELLED ? "/FILE" : path, &st) != 0
                  ? 5 : 0;
        }
    }

    afp_listing_free(&l);

    /* A change has the next two quanta asked again, by the reads alone. */
    if (ret == 0 && (read_check(&fake, fp, 4 * QUANTUM, QUANTUM, &eof)
                     != (int) QUANTUM
                     || read_check(&fake, fp, 5 * QUANTUM, QUANTUM, &eof)
                     != (int) QUANTUM || settle(&fake) != 0)) {
        ret = 6;
    } else if (ret == 0 && (asked_at(&fake, 4 * QUANTUM) != (changed ? 2U : 1U)
                            || asked_at(&fake, 5 * QUANTUM)
                            != (changed ? 2U : 1U))) {
        ret = 7;
    } else if (ret == 0 && afp_fake_server_count(&fake, afpGetFileDirParms)
               != (look == LISTED ? 1U : 2U)) {
        /* The lookup, then the stat: no look of the window's own */
        ret = 8;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 9;
    }

    return ret;
}

/* What the fork's name answers once a window reads it */
#define ANOTHER 1
#define NOTHING 2
#define FOLDER 3

/*!
 * @brief A record of another object at the fork's name closes nothing: the
 *        window goes on reading the fork's own bytes
 *
 * @param[in] what  ANOTHER (another node ID and date), NOTHING or FOLDER
 * @returns 0, or the number of the step that failed
 */
static int utest_a_record_of_another_object_keeps_the_window(int what)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct stat st;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    for (uint64_t at = 0; ret == 0 && at < 3 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    if (ret == 0 && (settle(&fake) != 0 || !first_window_open(&fake))) {
        ret = 3;
    } else if (ret == 0) {
        pthread_mutex_lock(&fake.lock);

        if (what == ANOTHER) {
            fake.params_cnid = FILE_CNID + 100;
            fake.params_date = htonl(FILE_DATE + 5);
        } else if (what == NOTHING) {
            fake.refuse = afpGetFileDirParms;
            fake.refusal = kFPObjectNotFound;
        } else {
            fake.params_dir = 1;
        }

        pthread_mutex_unlock(&fake.lock);

        if ((ml_getattr_fresh(&fake.volume, "/file", &st) == 0)
                == (what == NOTHING)) {
            ret = 4;
        }
    }

    for (uint64_t at = 3 * QUANTUM; ret == 0 && at < 7 * QUANTUM;
            at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 5;
        }
    }

    if (ret == 0 && (settle(&fake) != 0 || !first_window_open(&fake))) {
        ret = 6;
    }

    for (uint64_t at = 3 * QUANTUM; ret == 0 && at < 7 * QUANTUM;
            at += QUANTUM) {
        if (asked_at(&fake, at) != 1) {
            ret = 7;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A file longer than the prefetch opens its window with four quanta
 *        while the first's reply is held, and its read asks no more
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_longer_files_window_opens_with_four_quanta(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r = { .done = 0 };
    struct stat st;
    uint64_t upto;
    uint64_t most;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0
            || settle(&fake) != 0) {
        ret = 1;
    } else {
        /* The reader posts after its own send: the act is the take's next */
        unsigned int idle = counted(&takes);
        hold_aside(&fake, afpReadExt);

        if (start_read(&r, &fake, fp, 0, QUANTUM) != 0) {
            ret = 2;
        } else {
            if (afp_fake_server_wait_held(&fake) != 0
                    || await_count(&takes, idle + 1) != 0
                    || settle(&fake) != 0
                    || read_asks(&fake, &upto, &most) != 4
                    || asked_at(&fake, 3 * QUANTUM) != 1 || most != QUANTUM
                    || upto != 4 * QUANTUM) {
                ret = 3;
            }

            afp_fake_server_release(&fake);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 4;
            }
        }
    }

    if (ret == 0 && (settle(&fake) != 0
                     || read_asks(&fake, &upto, &most) != 4)) {
        ret = 5;
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A window another thread closed reopens with the opening's four
 *        quanta alone: not the eight read in a row's reach, nor its reply's
 *
 * Eight places; the fake server holds the reopening read's own reply aside.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reopened_window_asks_four_quanta(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading r = { .done = 0 };
    unsigned int asked;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 8, 1, 32 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    }

    for (uint64_t at = 0; ret == 0 && at < 8 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    if (ret == 0 && settle(&fake) != 0) {
        ret = 3;
    } else if (ret == 0) {
        /* A truncation's answer closes it; its act gives the places back */
        ll_fork_changed(&fake.volume, fp, 0, 0);

        if (first_window_open(&fake) || settle(&fake) != 0) {
            ret = 4;
        }
    }

    if (ret == 0) {
        /* The reader posts after its own send: the act is the take's next */
        unsigned int idle = counted(&takes);
        asked = read_asks(&fake, &upto, &most);
        hold_aside(&fake, afpReadExt);

        if (start_read(&r, &fake, fp, 8 * QUANTUM, QUANTUM) != 0) {
            ret = 5;
        } else {
            if (afp_fake_server_wait_held(&fake) != 0
                    || await_count(&takes, idle + 1) != 0
                    || settle(&fake) != 0
                    || read_asks(&fake, &upto, &most) != asked + 4) {
                ret = 6;
            }

            afp_fake_server_release(&fake);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 7;
            } else if (ret == 0 && (settle(&fake) != 0
                                    || read_asks(&fake, &upto, &most)
                                    != asked + 4)) {
                ret = 8;
            }
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 9;
    }

    return ret;
}

/* The fake server's file, which FPWriteExt writes and FPReadExt reads */
static unsigned char file_written[16 * QUANTUM];

/*!
 * @brief Have a running fake server's file keep FPWriteExt's bytes for
 *        FPReadExt, over each offset's byte, with a node ID per name
 *
 * @param[in,out] fake  the fake server
 */
static void serve_written(struct afp_fake_server *fake)
{
    for (size_t i = 0; i < sizeof(file_written); i++) {
        file_written[i] = afp_fake_server_byte(i);
    }

    pthread_mutex_lock(&fake->lock);
    fake->written = file_written;
    fake->written_room = sizeof(file_written);
    fake->read_written = 1;
    fake->cnid_by_name = 1;
    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief The place of the nth request of a command in the fake server's
 *        record
 *
 * @param[in] fake     the fake server
 * @param[in] command  the AFP command
 * @param[in] nth      its count from 0
 * @returns the place, or UINT_MAX where the record holds fewer or has filled
 */
static unsigned int recorded(struct afp_fake_server *fake, uint8_t command,
                             unsigned int nth)
{
    unsigned int place = UINT_MAX;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands && place == UINT_MAX; i++) {
        if (fake->commands[i] == command && nth-- == 0) {
            place = i;
        }
    }

    if (fake->ncommands >= sizeof(fake->commands)) {
        place = UINT_MAX;
    }

    pthread_mutex_unlock(&fake->lock);
    return place;
}

/*!
 * @brief Whether a write's FPWriteExt, then an FPFlushFork, then an FPReadExt
 *        reached the fake server in that order, as an Apple server needs
 *
 * @param[in] fake   the fake server
 * @param[in] reads  the FPReadExt before the one that follows the flush
 * @returns 1 where they did
 */
static int read_behind_the_flush(struct afp_fake_server *fake,
                                 unsigned int reads)
{
    unsigned int wrote = recorded(fake, afpWriteExt, 0);
    unsigned int flushed = recorded(fake, afpFlushFork, 0);
    unsigned int read = recorded(fake, afpReadExt, reads);
    return wrote != UINT_MAX && flushed != UINT_MAX && read != UINT_MAX
           && wrote < flushed && flushed < read;
}

/*!
 * @brief A write's answer that meets a place asked ahead, its reply not yet
 *        taken, closes the window: the reader reads the write's bytes
 *
 * The claim covers the place before its frame can leave.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_into_a_place_on_its_way_closes_the_window(void)
{
    static const char data[] = "written";
    char buf[sizeof(data)];
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    unsigned int target;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0) {
        return 1;
    }

    serve_written(&fake);
    /* The deferred sender held at its first ask, at a quantum: the reader's
     * own send is the point's first arrival. */
    target = hold_at(0, AFPC_POINT_AHEAD_SEND, 1);

    if (ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &forks[1]) != 0) {
        ret = 2;
    } else if (read_check(&fake, forks[0], 0, QUANTUM, &eof) != (int) QUANTUM
               || await_count(&held, target) != 0) {
        ret = 3;
    } else if (__atomic_load_n(&forks[0]->window->next, __ATOMIC_RELAXED)
               < 2 * QUANTUM) {
        ret = 4;
    } else {
        /* Held again once that ask has gone: the server reads it before the
         * write. */
        target = hold_at(1, AFPC_POINT_AHEAD_SENT, 0);
        let_go_held(0, 1);

        if (await_count(&held, target) != 0) {
            ret = 5;
        } else if (ml_write(&fake.volume, data, sizeof(data), QUANTUM, 0,
                            forks[1]) != (int) sizeof(data)
                   || first_window_open(&fake)) {
            ret = 6;
        }
    }

    let_go_held(0, 1);
    let_go_held(1, 1);

    if (ret == 0 && (settle(&fake) != 0
                     || ml_read(&fake.volume, buf, sizeof(buf), QUANTUM,
                                forks[0], &eof) != (int) sizeof(buf)
                     || memcmp(buf, data, sizeof(data)) != 0)) {
        ret = 7;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A write through another fork ends the file's windows; on an Apple
 *        server, with no window beside the writer, the read flushes it first
 *
 * @param[in] flags  the writer's open flags
 * @param[in] apple  1 for an Apple server
 * @param[in] name   the writer's path: the reader's, or another spelling
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_ends_the_windows(int flags, int apple,
                                          const char *name)
{
    static const char data[] = "written through another fork";
    char buf[sizeof(data)];
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    if (start_session(&fake, 4, 4, 1, 16 * QUANTUM) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    serve_written(&fake);

    if (apple) {
        fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;
    }

    if (ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, name, flags, &forks[1]) != 0) {
        ret = 2;
    }

    for (uint64_t at = 0; ret == 0 && at < 4 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, forks[0], at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 3;
        }
    }

    if (ret == 0 && (forks[0]->window != NULL) == apple) {
        ret = 4;
    } else if (ret == 0 && ml_write(&fake.volume, data, sizeof(data),
                                    5 * QUANTUM, 0, forks[1])
               != (int) sizeof(data)) {
        ret = 5;
    } else if (ret == 0 && (ml_read(&fake.volume, buf, sizeof(buf),
                                    5 * QUANTUM, forks[0], &eof)
                            != (int) sizeof(buf)
                            || memcmp(buf, data, sizeof(data)) != 0)) {
        ret = 6;
    } else if (ret == 0 && apple && !read_behind_the_flush(&fake, 4)) {
        ret = 7;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief On an Apple server a read beside a writer of the file goes as asked
 *        behind the flush, one FPReadExt, and opens no window
 *
 * @param[in] late   1 for a reader opened after the write, 0 for one before
 * @param[in] large  1 for a read of 64 KiB, 0 for 16 KiB of a short file
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_follows_the_flush(int late, int large)
{
    static const char data[] = "written through another fork";
    static char buf[QUANTUM];
    const uint32_t size = large ? QUANTUM : 16384;
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct stat st;
    uint64_t upto;
    uint64_t most;
    int eof = 0;
    int ret = 0;

    if (start_session(&fake, 4, 4, 1, large ? 16 * QUANTUM : 40000) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    serve_written(&fake);
    fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;

    if (ml_getattr(&fake.volume, "/file", &st) != 0
            || (!late && ml_open(&fake.volume, "/file", O_RDONLY, &forks[0])
                != 0)
            || ml_open(&fake.volume, "/file", O_WRONLY, &forks[1]) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 100, 0, forks[1])
               != (int) sizeof(data)) {
        ret = 3;
    } else if (late && (ml_getattr(&fake.volume, "/file", &st) != 0
                        || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0])
                        != 0)) {
        ret = 4;
    } else if (ml_read(&fake.volume, buf, size, 0, forks[0], &eof)
               != (int) size || memcmp(buf + 100, data, sizeof(data)) != 0) {
        ret = 5;
    } else if (!read_behind_the_flush(&fake, 0)) {
        ret = 6;
    } else if (settle(&fake) != 0 || read_asks(&fake, &upto, &most) != 1
               || forks[0]->window != NULL) {
        ret = 7;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief On an Apple server a write's answer past a window's asked bytes
 *        closes it, so the reader's next read there flushes the writer first
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_apple_write_past_the_asked_bytes_closes_the_window(void)
{
    static const char data[] = "written through another fork";
    char buf[sizeof(data)];
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct stat st;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    serve_written(&fake);
    fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;

    /* The window opens on a stat's record, an Apple open telling no length,
     * before the writer's open gates the reader; it asks [1, 4) quanta. */
    if (ml_getattr(&fake.volume, "/file", &st) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || read_check(&fake, forks[0], 0, QUANTUM, &eof) != (int) QUANTUM
            || settle(&fake) != 0) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/file", O_WRONLY, &forks[1]) != 0
               || !first_window_open(&fake)) {
        ret = 3;
    } else if (ml_write(&fake.volume, data, sizeof(data), 4 * QUANTUM, 0,
                        forks[1]) != (int) sizeof(data)
               || first_window_open(&fake)) {
        ret = 4;
    } else if (ml_read(&fake.volume, buf, sizeof(buf), 4 * QUANTUM, forks[0],
                       &eof) != (int) sizeof(buf)
               || memcmp(buf, data, sizeof(data)) != 0
               || !read_behind_the_flush(&fake, 4)) {
        ret = 5;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*! @brief A write on a thread of its own */
struct writing_apart {
    struct afp_volume *volume;
    struct afp_file_info *fp;
    int result;     /*!< ml_write()'s answer, under the points' lock */
    unsigned int done; /*!< whether it has answered, under the points' lock */
    pthread_t thread;
};

/*!
 * @brief Write 100 bytes at a fork's start, then tell the case
 *
 * @param[in,out] arg  the struct writing_apart
 * @returns NULL
 */
static void *write_apart(void *arg)
{
    static const char data[100];
    struct writing_apart *w = arg;
    int result = ml_write(w->volume, data, sizeof(data), 0, 0, w->fp);
    pthread_mutex_lock(&points_lock);
    w->result = result;
    w->done = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief A write to a file waits for no reader of it, whose place the fake
 *        server holds aside
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_waits_for_no_reader(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct reading r = { .done = 0 };
    struct writing_apart w = { .done = 0 };
    unsigned int waits;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 16 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || ml_open(&fake.volume, "/file", O_WRONLY | O_SYNC, &forks[1])
            != 0) {
        ret = 1;
    } else {
        /* The window's place at two quanta, its third FPReadExt, waits aside */
        hold_aside(&fake, afpReadExt);
        pthread_mutex_lock(&fake.hold_mutex);
        fake.hold_skip = 2;
        pthread_mutex_unlock(&fake.hold_mutex);
    }

    if (ret == 0 && (read_check(&fake, forks[0], 0, QUANTUM, &eof)
                     != (int) QUANTUM
                     || read_check(&fake, forks[0], QUANTUM, QUANTUM, &eof)
                     != (int) QUANTUM || settle(&fake) != 0)) {
        ret = 2;
    } else if (ret == 0) {
        waits = counted(&call_waits);
        w.volume = &fake.volume;
        w.fp = forks[1];

        if (start_read(&r, &fake, forks[0], 2 * QUANTUM, QUANTUM) != 0) {
            ret = 3;
        } else {
            if (afp_fake_server_wait_held(&fake) != 0
                    || await_count(&call_waits, waits + 1) != 0) {
                ret = 4;
            } else if (pthread_create(&w.thread, NULL, write_apart, &w) != 0) {
                ret = 5;
            } else {
                /* It returns while the reader's place stays aside. */
                if (await_count(&w.done, 1) != 0 || w.result != 100) {
                    ret = 6;
                }

                afp_fake_server_release(&fake);
                await_count(&w.done, 1);
                pthread_join(w.thread, NULL);
            }

            afp_fake_server_release(&fake);

            if (end_read(&r, NULL, 0) != (int) QUANTUM && ret == 0) {
                ret = 7;
            }
        }
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A window's done places read on a sleeping session give their bytes
 *        with no request, and the reads after the resume each its own
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_ahead_that_fails_keeps_the_bytes_right(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int asked;
    int eof = 0;
    int ret = 0;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    for (uint64_t at = 0; ret == 0 && at < 2 * QUANTUM; at += QUANTUM) {
        if (read_bytes(volume, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    if (ret == 0 && (settle_server(server) != 0 || !window_open(server))) {
        ret = 3;
    } else if (ret == 0 && (afp_server_suspend(server) != 0
                            || !afp_server_is_suspended(server))) {
        ret = 4;
    } else if (ret == 0) {
        asked = afp_fake_server_count(&fake, afpReadExt);

        if (read_bytes(volume, fp, 2 * QUANTUM, QUANTUM, &eof)
                != (int) QUANTUM
                || afp_fake_server_count(&fake, afpReadExt) != asked) {
            ret = 5;
        } else if (afp_server_resume(server, mesg, &len, sizeof(mesg)) != 0) {
            ret = 6;
        }
    }

    for (uint64_t at = 3 * QUANTUM; ret == 0 && at < 8 * QUANTUM;
            at += QUANTUM) {
        if (read_bytes(volume, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 7;
        }
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief The offset of the nth FPReadExt the fake server recorded
 *
 * @param[in] fake  the fake server
 * @param[in] nth   its count from 0
 * @returns the offset, or UINT64_MAX where the record holds fewer or has
 *          filled
 */
static uint64_t asked_nth(struct afp_fake_server *fake, unsigned int nth)
{
    unsigned int place = recorded(fake, afpReadExt, nth);
    uint64_t at = UINT64_MAX;

    if (place != UINT_MAX) {
        pthread_mutex_lock(&fake->lock);
        memcpy(&at, fake->requests[place] + 4, sizeof(at));
        pthread_mutex_unlock(&fake->lock);
        at = ntoh64(at);
    }

    return at;
}

/*!
 * @brief The FPReadExt requests the fake server recorded after the first
 *        request of a command
 *
 * @param[in] fake     the fake server
 * @param[in] command  the command
 * @returns the count, or UINT_MAX where the record holds no such request or
 *          has filled
 */
static unsigned int reads_after(struct afp_fake_server *fake, uint8_t command)
{
    unsigned int count = UINT_MAX;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        if (count != UINT_MAX) {
            count += fake->commands[i] == afpReadExt;
        } else if (fake->commands[i] == command) {
            count = 0;
        }
    }

    if (fake->ncommands >= sizeof(fake->commands)) {
        count = UINT_MAX;
    }

    pthread_mutex_unlock(&fake->lock);
    return count;
}

/*!
 * @brief The commands the fake server has recorded so far
 *
 * @param[in] fake  the fake server
 * @returns the count
 */
static unsigned int commands_recorded(struct afp_fake_server *fake)
{
    unsigned int count;
    pthread_mutex_lock(&fake->lock);
    count = fake->ncommands;
    pthread_mutex_unlock(&fake->lock);
    return count;
}

/*!
 * @brief The FPReadExt requests of one size the fake server recorded from a
 *        place in its record on
 *
 * @param[in] fake  the fake server
 * @param[in] from  the place, commands_recorded()'s count at an earlier step
 * @param[in] size  the bytes they ask
 * @returns the count, or UINT_MAX once the record has filled
 */
static unsigned int asks_of_size_from(struct afp_fake_server *fake,
                                      unsigned int from, uint64_t size)
{
    unsigned int count = 0;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = from; i < fake->ncommands; i++) {
        uint64_t asked;
        memcpy(&asked, fake->requests[i] + 12, sizeof(asked));
        count += fake->commands[i] == afpReadExt && ntoh64(asked) == size;
    }

    if (fake->ncommands >= sizeof(fake->commands)) {
        count = UINT_MAX;
    }

    pthread_mutex_unlock(&fake->lock);
    return count;
}

/* What a struct session_call runs */
#define SESSION_SUSPEND 0
#define SESSION_RECONNECT 1
#define SESSION_UNMOUNT 2

/*! @brief A session's suspend, reconnect or unmount on a thread of its own */
struct session_call {
    struct afp_server *server;
    struct afp_volume *volume;  /*!< the volume an unmount detaches */
    int what;           /*!< SESSION_SUSPEND, SESSION_RECONNECT or _UNMOUNT */
    int result;         /*!< its answer, under the points' lock */
    unsigned int done;  /*!< whether it has answered, under the points' lock */
    int started;
    pthread_t thread;
};

/*!
 * @brief Run a struct session_call's suspend, reconnect or unmount, then tell
 *        the case it has answered
 *
 * @param[in,out] arg  the struct session_call
 * @returns NULL
 */
static void *session_apart(void *arg)
{
    struct session_call *c = arg;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    int result = c->what == SESSION_RECONNECT
                 ? afp_server_reconnect(c->server, mesg, &len, sizeof(mesg))
                 : c->what == SESSION_UNMOUNT ? afp_unmount_volume(c->volume, 0)
                 : afp_server_suspend(c->server);
    pthread_mutex_lock(&points_lock);
    c->result = result;
    c->done = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief Start a session's suspend, reconnect or unmount on a thread of its
 *        own
 *
 * @param[out]    c       the call
 * @param[in,out] volume  the session's volume
 * @param[in]     what    SESSION_SUSPEND, SESSION_RECONNECT or
 *                        SESSION_UNMOUNT
 * @returns 0, or -1 where the thread is not made
 */
static int start_session_call(struct session_call *c,
                              struct afp_volume *volume, int what)
{
    c->server = volume->server;
    c->volume = volume;
    c->what = what;
    c->result = 0;
    c->done = 0;
    c->started = pthread_create(&c->thread, NULL, session_apart, c) == 0;
    return c->started ? 0 : -1;
}

/*!
 * @brief Wait for a session's call to answer, and join it
 *
 * @param[in,out] c  the call
 * @returns its answer, or INT_MIN where it was not started or has not
 *          answered, its thread then left started
 */
static int end_session_call(struct session_call *c)
{
    if (!c->started || await_count(&c->done, 1) != 0) {
        return INT_MIN;
    }

    pthread_join(c->thread, NULL);
    c->started = 0;
    return c->result;
}

/*!
 * @brief Run the release's detach of a struct closing's fork's window, then
 *        tell the case it has returned
 *
 * @param[in,out] arg  the struct closing
 * @returns NULL
 */
static void *detach_apart(void *arg)
{
    struct closing *c = arg;
    ahead_detach(c->fp);
    pthread_mutex_lock(&points_lock);
    c->done = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief A window closed with asked places no reader references gives them up
 *        at the deferred sender's act: their late replies take no quantum
 *
 * The fake server holds the first ask ahead, and so each one behind it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_closed_windows_late_replies_take_no_quanta(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int taken = 0;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        fake.hold = afpReadExt;
        fake.hold_skip = 1;

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                || afp_fake_server_wait_held(&fake) != 0
                || await_port(fake.server) != 0) {
            ret = 2;
        } else {
            taken = counted(&quantum_takes);
            ll_fork_changed(&fake.volume, fp, 0, 0);

            if (first_window_open(&fake) || await_port(fake.server) != 0) {
                ret = 3;
            }
        }

        afp_fake_server_release(&fake);

        /* The reader's own and the asks at one to three quanta */
        if (ret == 0 && (settle(&fake) != 0
                         || afp_fake_server_count(&fake, afpReadExt) != 4
                         || counted(&quantum_takes) != taken)) {
            ret = 4;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief Under a suspend's mark a read two places past the window's next
 *        offset sends each place before its own, and each read has its bytes
 *
 * The deferred sender waits before its acts; the suspend after its take.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_under_the_mark_sends_the_places_before_it(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct session_call suspend = { .started = 0 };
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int target;
    int eof = 0;
    int ret = 0;
    int rc;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    hold_acts(1);

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM) {
        ret = 2;
    } else {
        /* The suspend's second wait beside a reconnect, its first after the
         * take; connect_dropped()'s is the first */
        target = hold_at(0, AFPC_POINT_AWAIT, 1);

        if (start_session_call(&suspend, volume, SESSION_SUSPEND) != 0
                || await_count(&held, target) != 0) {
            ret = 3;
        } else if (read_bytes(volume, fp, 3 * QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM) {
            ret = 4;
        } else if (asked_nth(&fake, 1) != QUANTUM
                   || asked_nth(&fake, 2) != 2 * QUANTUM
                   || asked_nth(&fake, 3) != 3 * QUANTUM) {
            ret = 5;
        } else if (read_bytes(volume, fp, QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM
                   || read_bytes(volume, fp, 2 * QUANTUM, QUANTUM, &eof)
                   != (int) QUANTUM
                   || afp_fake_server_count(&fake, afpReadExt) != 4) {
            ret = 6;
        }
    }

    let_go_held(0, 1);
    rc = end_session_call(&suspend);

    if (suspend.started) {
        /* A suspend that never answered holds the session. */
        return ret ? ret : 7;
    }

    if (ret == 0 && rc != 0) {
        ret = 7;
    } else if (ret == 0
               && afp_server_resume(server, mesg, &len, sizeof(mesg)) != 0) {
        ret = 8;
    }

    hold_acts(0);
    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief An ask the deferred sender claimed before a suspend's mark and sends
 *        after it is refused at its slot: no FPReadExt after FPZzzzz
 *
 * @param[in] tail  0: the fake server holds FPZzzzz while the ask goes;
 *                  1: the suspend is held after its end, the mark cleared
 * @returns 0, or the number of the step that failed
 */
static int utest_an_ask_claimed_before_the_mark_is_refused_after_it(int tail)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct session_call suspend = { .started = 0 };
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int target;
    int eof = 0;
    int ret = 0;
    int rc;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    /* The deferred sender's first ask, past the act's tests */
    target = hold_at(0, AFPC_POINT_AHEAD_SEND, 1);

    if (read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || await_count(&held, target) != 0) {
        ret = 2;
    } else if (tail) {
        target = hold_at(1, AFPC_POINT_SUSPEND_ASLEEP, 0);

        if (start_session_call(&suspend, volume, SESSION_SUSPEND) != 0
                || await_count(&held, target) != 0) {
            ret = 3;
        }
    } else {
        fake.hold = afpZzzzz;

        if (start_session_call(&suspend, volume, SESSION_SUSPEND) != 0
                || afp_fake_server_wait_held(&fake) != 0) {
            ret = 3;
        }
    }

    let_go_held(0, 1);

    if (ret == 0 && await_port(server) != 0) {
        ret = 4;
    }

    let_go_held(1, 1);
    afp_fake_server_release(&fake);
    rc = end_session_call(&suspend);

    if (suspend.started) {
        /* A suspend that never answered holds the session. */
        return ret ? ret : 5;
    }

    if (ret == 0 && rc != 0) {
        ret = 5;
    } else if (ret == 0
               && (afp_server_resume(server, mesg, &len, sizeof(mesg)) != 0
                   || settle_server(server) != 0)) {
        ret = 6;
    } else if (ret == 0 && reads_after(&fake, afpZzzzz) != 0) {
        ret = 7;
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A window detached as the deferred sender waits for a place for it
 *        goes back once that send returns refused; the detach does not wait
 *
 * Two places, as a session's replay cache of two gives; the fake server holds
 * the first ask ahead, so the third waits.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_detached_beside_a_place_wait_goes_back_after_it(
    void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct closing c = { .done = 0 };
    unsigned int waits;
    int started = 0;
    int joined = 0;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        pthread_mutex_lock(&fake.server->ring.lock);
        fake.server->ring.length = 2;
        pthread_mutex_unlock(&fake.server->ring.lock);
        hold_acts(1);
        fake.hold = afpReadExt;
        fake.hold_skip = 1;
        waits = counted(&place_waits);
        c.volume = &fake.volume;
        c.fp = fp;

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }

        hold_acts(0);

        if (ret == 0 && await_count(&place_waits, waits + 1) != 0) {
            ret = 3;
        } else if (ret == 0) {
            started = pthread_create(&c.thread, NULL, detach_apart, &c) == 0;
            joined = started && end_close(&c) == 0;

            if (!joined || rings_windows_taken(fake.server) != 1) {
                ret = 4;
            }
        }

        afp_fake_server_release(&fake);

        if (started && !joined && end_close(&c) != 0) {
            /* A detach that never returned holds the session. */
            return ret;
        }

        if (ret == 0 && (settle(&fake) != 0
                         || rings_windows_taken(fake.server) != 0
                         || asked_at(&fake, 3 * QUANTUM) != 0)) {
            ret = 5;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A full replay cache has the deferred sender wait for a place, the
 *        reader reading its own quantum; then each quantum is asked once
 *
 * Two places; the fake server holds the first ask ahead and every reply
 * behind it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_full_replay_cache_asks_for_less(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    unsigned int waits;
    int eof = 0;
    int ret = 0;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        pthread_mutex_lock(&fake.server->ring.lock);
        fake.server->ring.length = 2;
        pthread_mutex_unlock(&fake.server->ring.lock);
        fake.hold = afpReadExt;
        fake.hold_skip = 1;
        waits = counted(&place_waits);

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM
                || first_asked(&fake) != 0) {
            ret = 2;
        } else if (await_count(&place_waits, waits + 1) != 0) {
            ret = 3;
        }
    }

    afp_fake_server_release(&fake);

    for (uint64_t at = QUANTUM; ret == 0 && at < 8 * QUANTUM; at += QUANTUM) {
        if (read_check(&fake, fp, at, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 4;
        }
    }

    if (ret == 0 && settle(&fake) != 0) {
        ret = 5;
    }

    for (uint64_t at = 0; ret == 0 && at < 8 * QUANTUM; at += QUANTUM) {
        if (asked_at(&fake, at) != 1) {
            ret = 6;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A window closed beside an asked and a claimed place, each waited on,
 *        and one mid-receive: each reader has its bytes, the entry back once
 *
 * The claim's end gives the mid-receive place up, under the window's lock
 * until the pass ends.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_beside_three_places_gives_its_entry_back_once(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct reading readers[2];
    unsigned int base;
    unsigned int waits;
    unsigned int on = 0;
    int eof = 0;
    int ret = 0;
    int rc;

    if (start_reading(&fake, 4, 1, 8 * QUANTUM) != 0
            || ml_open(&fake.volume, "/file", O_RDONLY, &fp) != 0) {
        ret = 1;
    } else {
        hold_acts(1);

        if (read_check(&fake, fp, 0, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }
    }

    if (ret == 0) {
        /* The asks at one, two and three quanta: the first aside, the
         * second's reply held in its pass, the third held before its send */
        hold_aside(&fake, afpReadExt);
        base = counted(&held);
        hold_at(0, AFPC_POINT_READ_PASS, 0);
        hold_at(1, AFPC_POINT_AHEAD_SEND, 2);
        hold_acts(0);

        if (await_count(&held, base + 2) != 0) {
            ret = 3;
        }
    }

    /* The reader at one quantum waits on its call, at three on the claim. */
    for (; ret == 0 && on < 2; on++) {
        const unsigned int *count = on ? &claim_waits : &call_waits;
        waits = counted(count);

        if (start_read(&readers[on], &fake, fp, (1 + 2 * on) * QUANTUM,
                       QUANTUM) != 0) {
            ret = 4;
            break;
        }

        if (await_count(count, waits + 1) != 0) {
            ret = 5;
        }
    }

    if (ret == 0) {
        ll_fork_changed(&fake.volume, fp, 0, 0);
        waits = counted(&pass_waits);
        let_go_held(1, 1);

        if (first_window_open(&fake)
                || await_count(&pass_waits, waits + 1) != 0) {
            ret = 6;
        }
    }

    let_go_held(0, 1);
    let_go_held(1, 1);
    afp_fake_server_release(&fake);

    for (unsigned int i = 0; i < on; i++) {
        if ((rc = end_read(&readers[i], NULL, 0)) == INT_MIN) {
            /* A reader that never answered holds the session. */
            return ret ? ret : 7;
        }

        if (rc != (int) QUANTUM && ret == 0) {
            ret = 7;
        }
    }

    if (ret == 0 && (settle(&fake) != 0
                     || rings_windows_taken(fake.server) != 1)) {
        ret = 8;
    } else if (ret == 0) {
        ml_close(&fake.volume, fp);
        fork_record_put(fp);
        fp = NULL;

        if (rings_windows_taken(fake.server) != 0
                || fake.server->ahead_ring.made != 1) {
            ret = 9;
        }
    }

    if (finish(&fake, &fp, 1) != 0 && ret == 0) {
        ret = 10;
    }

    return ret;
}

/*!
 * @brief A window's opening and a reconnect's gates in either order: the
 *        window has the reconnect's quantum, or the reconnect closes it
 *
 * The reconnect's DSIOpenSession answers half the quantum.
 *
 * @param[in] reconnect_first  1 for the reconnect before the opening's take,
 *                             0 for the take before the reconnect's gates
 * @returns 0, or the number of the step that failed
 */
static int utest_an_opening_beside_a_reconnect_keeps_no_old_quantum(
    int reconnect_first)
{
    const unsigned int smaller = QUANTUM / 2;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct session_call reconnect = { .started = 0 };
    struct reading r;
    unsigned int stored;
    unsigned int target;
    unsigned int waits;
    int reading = 0;
    int ret = 0;
    int rc;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    pthread_mutex_lock(&fake.lock);
    fake.session_quantum = smaller;
    pthread_mutex_unlock(&fake.lock);
    stored = counted(&end_stores);
    afp_fake_server_drop(&fake);

    if (await_count(&end_stores, stored + 1) != 0) {
        ret = 2;
    } else if (!reconnect_first) {
        target = hold_at(0, AFPC_POINT_CONNECT_GENERATION, 0);
        waits = counted(&reconnect_waits);

        if (start_session_call(&reconnect, volume, SESSION_RECONNECT) != 0
                || await_count(&held, target) != 0) {
            ret = 3;
        } else if (start_read_on(&r, volume, fp, 0, QUANTUM) != 0) {
            ret = 4;
        } else {
            reading = 1;

            /* Its own send refused beside the reconnect, it waits as asked. */
            if (await_count(&reconnect_waits, waits + 1) != 0
                    || !window_open(server)
                    || rings_window(server, 0)->quantum != QUANTUM) {
                ret = 5;
            }
        }
    } else {
        /* The opener's take, before its ring's lock */
        target = hold_at(0, AFPC_POINT_RING_LOCK, 0);

        if (start_read_on(&r, volume, fp, 0, QUANTUM) != 0) {
            ret = 3;
        } else {
            reading = 1;

            if (await_count(&held, target) != 0
                    || start_session_call(&reconnect, volume,
                                          SESSION_RECONNECT) != 0) {
                ret = 4;
            } else if (end_session_call(&reconnect) != 0) {
                ret = 5;
            }
        }
    }

    let_go_held(0, 1);
    rc = end_session_call(&reconnect);

    if (reconnect.started) {
        /* A reconnect that never answered holds the session. */
        return ret ? ret : 6;
    }

    if (ret == 0 && !reconnect_first && rc != 0) {
        ret = 6;
    }

    if (reading && (rc = end_read(&r, NULL, 0)) != (int) QUANTUM) {
        if (rc == INT_MIN) {
            /* A reader that never answered holds the session. */
            return ret ? ret : 7;
        }

        ret = ret ? ret : 7;
    }

    if (ret == 0 && (reconnect_first
                     ? !window_open(server)
                     || rings_window(server, 0)->quantum != smaller
                     : window_open(server))) {
        ret = 8;
    }

    unmount_reading(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief Asks of the old quantum, held across a reconnect that halves it, reach
 *        none of its connections: the deferred sender's and an opener's
 *
 * The reconnect is held after its generation's move while the second fork
 * opens its window.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_old_quantum_asks_reach_no_reconnected_connection(void)
{
    const unsigned int smaller = QUANTUM / 2;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct session_call reconnect = { .started = 0 };
    struct reading r;
    unsigned int stored;
    unsigned int base;
    unsigned int from = 0;
    int reading = 0;
    int eof = 0;
    int ret = 0;
    int rc;

    if ((server = mount_reading(&fake, 4, &volume, &forks[0])) == NULL) {
        return 1;
    }

    base = counted(&held);
    /* The deferred sender's first ask, past its gate test */
    hold_at(0, AFPC_POINT_AHEAD_SEND, 1);

    if (ml_open(volume, "/file", O_RDONLY, &forks[1]) != 0
            || read_bytes(volume, forks[0], 0, QUANTUM, &eof) != (int) QUANTUM
            || await_count(&held, base + 1) != 0) {
        ret = 2;
    } else {
        pthread_mutex_lock(&fake.lock);
        fake.session_quantum = smaller;
        pthread_mutex_unlock(&fake.lock);
        stored = counted(&end_stores);
        hold_at(1, AFPC_POINT_CONNECT_GENERATION, 0);
        afp_fake_server_drop(&fake);

        if (await_count(&end_stores, stored + 1) != 0
                || start_session_call(&reconnect, volume, SESSION_RECONNECT)
                != 0 || await_count(&held, base + 2) != 0) {
            ret = 3;
        } else {
            /* The second fork's opener, between its claim and its send */
            hold_at(2, AFPC_POINT_AHEAD_SEND, 0);

            if (start_read_on(&r, volume, forks[1], 0, QUANTUM) != 0) {
                ret = 4;
            } else {
                reading = 1;

                if (await_count(&held, base + 3) != 0) {
                    ret = 5;
                }
            }
        }

        let_go_held(1, 1);
        rc = end_session_call(&reconnect);

        if (reconnect.started) {
            /* A reconnect that never answered holds the session. */
            return ret ? ret : 6;
        }

        if (ret == 0 && rc != 0) {
            ret = 6;
        }

        from = commands_recorded(&fake);
    }

    let_go_held(2, 1);
    let_go_held(0, 1);

    if (reading && (rc = end_read(&r, NULL, 0)) != (int) QUANTUM) {
        if (rc == INT_MIN) {
            /* A reader that never answered holds the session. */
            return ret ? ret : 7;
        }

        ret = ret ? ret : 7;
    }

    if (ret == 0 && (settle_server(server) != 0
                     || asks_of_size_from(&fake, from, QUANTUM) != 0
                     || asks_of_size_from(&fake, from, smaller) != 2)) {
        ret = 8;
    }

    if (forks[1]) {
        ml_close(volume, forks[1]);
        fork_record_put(forks[1]);
    }

    unmount_reading(&fake, server, volume, forks[0]);
    return ret;
}

/*!
 * @brief Wait for a removed server's free, then check that every quantum
 *        mapped has been unmapped
 *
 * @param[in] before  the servers freed before the removal
 * @returns 0, or -1 where a quantum stays mapped or the free never comes
 */
static int freed_level(unsigned int before)
{
    return await_count(&frees, before + 1) == 0
           && tally(&maps) == tally(&unmaps) ? 0 : -1;
}

/* How utest_a_sent_claim_outlives_its_forks_free() frees the fork */
#define BY_RELEASE 0
#define BY_UNMOUNT 1

/*!
 * @brief A fork freed beside the deferred sender's claims: the sent one, its
 *        reply held past the free, is given up once, and no unsent one goes
 *
 * The release's FPCloseFork is answered before the reply aside, a second fork
 * keeping the read answerable; the unmount's waits behind the reply held.
 *
 * @param[in] how  BY_RELEASE or BY_UNMOUNT
 * @returns 0, or the number of the step that failed
 */
static int utest_a_sent_claim_outlives_its_forks_free(int how)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other = NULL;
    struct session_call unmount = { .started = 0 };
    unsigned int base;
    unsigned int taken = 0;
    unsigned int waits;
    unsigned int before;
    int eof = 0;
    int ret = 0;
    int rc;

    if ((server = mount_reading(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    /* The deferred sender's first ask, held, its sender held after it */
    if (how == BY_RELEASE) {
        hold_aside(&fake, afpReadExt);
    } else {
        fake.hold = afpReadExt;
    }

    pthread_mutex_lock(&fake.hold_mutex);
    fake.hold_skip = 1;
    pthread_mutex_unlock(&fake.hold_mutex);
    base = counted(&held);
    hold_at(0, AFPC_POINT_AHEAD_SENT, 0);

    if ((how == BY_RELEASE
            && ml_open(volume, "/file", O_RDONLY, &other) != 0)
            || read_bytes(volume, fp, 0, QUANTUM, &eof) != (int) QUANTUM
            || await_count(&held, base + 1) != 0
            || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else if (how == BY_RELEASE) {
        ml_close(volume, fp);
        fork_record_put(fp);
    } else {
        waits = counted(&call_waits);
        hold_at(1, AFPC_POINT_DETACH_FREED, 0);

        if (start_session_call(&unmount, volume, SESSION_UNMOUNT) != 0
                || await_count(&call_waits, waits + 1) != 0) {
            ret = 3;
        }
    }

    fp = NULL;
    taken = counted(&quantum_takes);

    if (ret == 0 && (rings_windows_taken(server) != 1
                     || (how == BY_RELEASE
                         && afp_fake_server_count(&fake, afpCloseFork) != 1))) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    /* The reply, read before the unmount's FPCloseFork or the barrier's,
     * takes a quantum before the deferred sender's claim ends */
    if (ret == 0 && (how == BY_RELEASE
                     ? afp_getsrvrmsg(server, AFPMESG_LOGIN, 1, NULL) != 0
                     : await_count(&held, base + 2) != 0)) {
        ret = 5;
    } else if (ret == 0 && counted(&quantum_takes) != taken + 1) {
        ret = 5;
    }

    let_go_held(0, 1);

    if (ret == 0 && (settle_server(server) != 0
                     || asked_at(&fake, 2 * QUANTUM) != 0
                     || asked_at(&fake, 3 * QUANTUM) != 0
                     || rings_windows_taken(server) != 0
                     || spares_held(server) != 1)) {
        ret = 6;
    }

    before = counted(&frees);
    let_go_held(1, 1);

    if (how == BY_UNMOUNT) {
        rc = end_session_call(&unmount);

        if (unmount.started) {
            /* An unmount that never answered holds the session. */
            return ret ? ret : 7;
        }

        if (ret == 0 && rc != 0) {
            ret = 7;
        }
    } else {
        if (other) {
            ml_close(volume, other);
            fork_record_put(other);
        }

        afp_logout(server);
        afp_server_remove(server);
    }

    if (freed_level(before) != 0 && ret == 0) {
        ret = 8;
    }

    afp_fake_server_stop_listening(&fake);
    return ret;
}

/* Which giver utest_a_quantum_past_the_cap_is_unmapped_unlocked() holds */
#define BY_SLIDE 0
#define BY_DETACH 1
#define BY_ACT 2
#define BY_CLAIM 3
#define BY_REOPEN 4

/*!
 * @brief With the list full at a cap of two, a giver held at its unmap holds
 *        no lock of the window or the fork: another read of the fork returns
 *
 * The giver: a reader's slide, its give-back at a read elsewhere or its detach
 * before a reopening, or the deferred sender's act on a closed window or claim.
 *
 * @param[in] giver  BY_SLIDE, BY_DETACH, BY_ACT, BY_CLAIM or BY_REOPEN
 * @returns 0, or the number of the step that failed
 */
static int utest_a_quantum_past_the_cap_is_unmapped_unlocked(int giver)
{
    const uint64_t q = QUANTUM;
    const int reader = giver == BY_SLIDE || giver == BY_DETACH;
    const size_t size = reader ? QUANTUM : 4096;
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct reading first;
    struct reading second;
    struct stat st;
    unsigned int base = 0;
    int firsts = 0;
    int seconds = 0;
    int eof = 0;
    int ret = 0;
    int rc = 0;

    if (start_reading(&fake, 2, 1, 8 * QUANTUM) != 0) {
        ret = 1;
    } else {
        fake.cnid_by_name = 1;

        if (ml_open(&fake.volume, "/data", O_RDONLY, &forks[0]) != 0
                || ml_open(&fake.volume, "/b", O_RDONLY, &forks[1]) != 0) {
            ret = 1;
        }
    }

    /* Each window's places at one and two quanta done, the list empty */
    for (unsigned int i = 0; ret == 0 && i < 2; i++) {
        hold_acts(1);

        if (read_check(&fake, forks[i], 0, QUANTUM, &eof) != (int) QUANTUM) {
            ret = 2;
        }

        hold_acts(0);

        if (ret == 0 && settle(&fake) != 0) {
            ret = 2;
        }
    }

    if (ret == 0) {
        /* The second fork's detach fills the list. */
        ml_close(&fake.volume, forks[1]);
        fork_record_put(forks[1]);
        forks[1] = NULL;
        base = counted(&held);

        if (spares_held(fake.server) != 2) {
            ret = 3;
        }
    }

    if (ret == 0 && reader) {
        hold_acts(1);
        hold_at(0, AFPC_POINT_QUANTUM_UNMAP, 0);
        firsts = start_read(&first, &fake, forks[0],
                            giver == BY_SLIDE ? q : 6 * q, QUANTUM) == 0;

        if (!firsts || await_count(&held, base + 1) != 0) {
            ret = 4;
        }
    } else if (ret == 0 && giver == BY_ACT) {
        hold_at(0, AFPC_POINT_QUANTUM_UNMAP, 0);
        fake.params_date = htonl(FILE_DATE + 1);

        if (ml_getattr_fresh(&fake.volume, "/data", &st) != 0
                || await_count(&held, base + 1) != 0) {
            ret = 4;
        }
    } else if (ret == 0 && giver == BY_REOPEN) {
        /* The act held, the stat's close leaves the quanta to the detach. */
        hold_acts(1);
        fake.params_date = htonl(FILE_DATE + 1);

        if (ml_getattr_fresh(&fake.volume, "/data", &st) != 0) {
            ret = 4;
        } else {
            hold_at(0, AFPC_POINT_QUANTUM_UNMAP, 0);
            firsts = start_read(&first, &fake, forks[0], q, QUANTUM) == 0;

            if (!firsts || await_count(&held, base + 1) != 0) {
                ret = 4;
            }
        }
    } else if (ret == 0) {
        /* The claim at three quanta that the read's slide brings */
        hold_at(1, AFPC_POINT_AHEAD_SENT, 0);

        if (read_check(&fake, forks[0], q, QUANTUM, &eof) != (int) QUANTUM
                || await_count(&held, base + 1) != 0
                || afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0) {
            ret = 4;
        } else {
            fake.params_date = htonl(FILE_DATE + 1);
            hold_at(0, AFPC_POINT_QUANTUM_UNMAP, 0);

            if (ml_getattr_fresh(&fake.volume, "/data", &st) != 0) {
                ret = 4;
            }

            let_go_held(1, 1);

            if (ret == 0 && await_count(&held, base + 2) != 0) {
                ret = 4;
            }
        }
    }

    /* The next range of a slide or of a read elsewhere, else a read as
     * asked that detaches the closed window */
    if (ret == 0) {
        seconds = start_read(&second, &fake, forks[0],
                             giver == BY_SLIDE ? 2 * q
                             : giver == BY_DETACH ? 7 * q
                             : giver == BY_REOPEN ? 0 : 5 * q, size) == 0;
        rc = seconds ? end_read(&second, NULL, 0) : INT_MIN;

        if (rc != (int) size) {
            ret = 5;
        }

        seconds = seconds && rc == INT_MIN;
    }

    let_go_held(0, 1);
    let_go_held(1, 1);
    hold_acts(0);

    if ((seconds && end_read(&second, NULL, 0) == INT_MIN)
            || (firsts && (rc = end_read(&first, NULL, 0)) == INT_MIN)) {
        /* A reader that never answered holds the session. */
        return ret ? ret : 6;
    }

    if (ret == 0 && firsts && rc != (int) QUANTUM) {
        ret = 6;
    } else if (ret == 0 && settle(&fake) != 0) {
        ret = 7;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 8;
    }

    return ret;
}

/*!
 * @brief A fork exchanged under another spelling of one node ID reopens its
 *        window under the node ID it took, which the other file's write closes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_exchange_under_another_spelling_moves_the_window(void)
{
    static const char data[] = "written through the exchanged name";
    char buf[sizeof(data)];
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    int eof = 0;
    int ret = 0;

    if (start_session(&fake, 4, 4, 1, 16 * QUANTUM) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    serve_written(&fake);

    if (ml_open(&fake.volume, "/data", O_RDWR, &forks[0]) != 0
            || read_check(&fake, forks[0], 0, QUANTUM, &eof) != (int) QUANTUM
            || settle(&fake) != 0 || !first_window_open(&fake)) {
        ret = 2;
    } else if (ml_exchange(&fake.volume, "/Data", "/b") != 0
               || first_window_open(&fake)) {
        ret = 3;
    } else if (read_check(&fake, forks[0], QUANTUM, QUANTUM, &eof)
               != (int) QUANTUM || settle(&fake) != 0
               || !first_window_open(&fake)) {
        ret = 4;
    } else if (ml_open(&fake.volume, "/b", O_RDWR, &forks[1]) != 0
               || ml_write(&fake.volume, data, sizeof(data), 3 * QUANTUM, 0,
                           forks[1]) != (int) sizeof(data)
               || ml_fsync(&fake.volume, forks[1]) != 0) {
        ret = 5;
    } else if (ml_read(&fake.volume, buf, sizeof(buf), 3 * QUANTUM, forks[0],
                       &eof) != (int) sizeof(buf)
               || memcmp(buf, data, sizeof(data)) != 0) {
        ret = 6;
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A place an out-of-order read sent, its reply aside past the close, is
 *        given up at its last read's drop: no quantum taken; a held run lands
 *
 * The deferred sender waits before its send of the place below it, which a
 * second read spans with it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_out_of_order_places_late_reply_takes_no_quantum(void)
{
    static const char data[] = "held behind a write on its way";
    const uint64_t q = QUANTUM;
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct reading spanning;
    struct stat st;
    unsigned int base;
    unsigned int waits;
    int spans = 0;
    int eof = 0;
    int ret = 0;
    int rc = 0;

    if (start_session(&fake, 4, 4, 1, 16 * QUANTUM) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    serve_written(&fake);
    hold_acts(1);

    if (ml_open(&fake.volume, "/file", O_RDONLY, &forks[0]) != 0
            || read_check(&fake, forks[0], 0, q, &eof) != (int) q) {
        ret = 2;
    } else {
        /* The act's asks at one to three quanta, the last held before it */
        base = counted(&held);
        hold_at(0, AFPC_POINT_AHEAD_SEND, 2);
        hold_acts(0);

        if (await_count(&held, base + 1) != 0
                || afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0) {
            ret = 3;
        }
    }

    for (uint64_t at = q; ret == 0 && at < 3 * q; at += q) {
        if (read_check(&fake, forks[0], at, q, &eof) != (int) q) {
            ret = 4;
        }
    }

    if (ret == 0) {
        /* The read at five quanta sends four, aside, and its own */
        hold_aside(&fake, afpReadExt);
        waits = counted(&claim_waits);

        if (read_check(&fake, forks[0], 5 * q, q, &eof) != (int) q) {
            ret = 5;
        } else if (!(spans = start_read(&spanning, &fake, forks[0],
                                        3 * q + q / 2, q) == 0)
                   || await_count(&claim_waits, waits + 1) != 0) {
            ret = 6;
        } else {
            dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "file", 0);
            fake.params_date = htonl(FILE_DATE + 1);

            if (ml_getattr_fresh(&fake.volume, "/file", &st) != 0
                    || first_window_open(&fake)) {
                ret = 7;
            }
        }
    }

    /* The refused claim's next act waits until the spanning read returns. */
    hold_acts(1);
    let_go_held(0, 1);

    if (spans && (rc = end_read(&spanning, NULL, 0)) != (int) q) {
        if (rc == INT_MIN) {
            /* A reader that never answered holds the session. */
            return ret ? ret : 8;
        }

        ret = ret ? ret : 8;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0
                     || spares_held(fake.server)
                     != tally(&maps) - tally(&unmaps))) {
        ret = 9;
    }

    hold_acts(0);

    if (ret == 0) {
        /* The second write, behind the first's answer aside, is held. */
        hold_aside(&fake, afpWriteExt);

        if (ml_open(&fake.volume, "/file", O_WRONLY, &forks[1]) != 0
                || ml_write(&fake.volume, data, 10, 10 * q, 0, forks[1]) != 10
                || afp_fake_server_wait_held(&fake) != 0
                || ml_write(&fake.volume, data + 10, sizeof(data) - 10,
                            10 * q + 10, 0, forks[1])
                != (int)(sizeof(data) - 10)) {
            ret = 10;
        }

        afp_fake_server_release(&fake);

        if (ret == 0 && ml_fsync(&fake.volume, forks[1]) != 0) {
            ret = 11;
        }

        pthread_mutex_lock(&fake.lock);

        if (ret == 0 && memcmp(file_written + 10 * q, data, sizeof(data))) {
            ret = 11;
        }

        pthread_mutex_unlock(&fake.lock);
    }

    if (finish(&fake, forks, 2) != 0 && ret == 0) {
        ret = 12;
    }

    return ret;
}

/*!
 * @brief Run the read-ahead ring's and the spare quanta's checks as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    afpc_set_test_point(test_points);
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    TEST_int(utest_a_failed_make_gives_no_window(), 0,
             "a window's failed make gives none, and the next take makes it");
    TEST_int(utest_a_window_given_back_is_taken_again(), 0,
             "a window given back is the next opener's, with none made");
    TEST_int(utest_a_full_ring_gives_no_window(), 0,
             "with 128 windows taken, the next take gives none");
    TEST_int(utest_values_with_no_node_id_close_no_window(), 0,
             "a reply's values with no node ID close no window");
    TEST_int(utest_spares_are_kept_to_the_cap(), 0,
             "a quantum given back is the next take's, and past the cap its "
             "giver's");
    TEST_int(utest_a_spare_of_an_old_size_is_freed_at_the_take(), 0,
             "a spare of an old size is unmapped at the take");
#ifdef TEST_POISON
    TEST_int(utest_a_spare_is_poisoned_whole(), 0,
             "a spare quantum is poisoned whole, and a taken one not");
#else
    test_tap_skip("a spare quantum is poisoned whole, and a taken one not",
                  "built without AddressSanitizer");
#endif
    TEST_int(init_uams(), 0, "the login methods are registered");
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_reads_in_order_read_ahead(), 0,
             "reads in order read ahead, each quantum asked once");
    TEST_int(utest_a_read_of_64_kib_opens_a_window(), 0,
             "a small read opens no window, and a read of 64 KiB opens one");
    TEST_int(utest_a_short_file_is_read_whole(AT_START), 0,
             "a file within the prefetch read in pieces is asked whole");
    TEST_int(utest_a_short_file_is_read_whole(OF_ONE), 0,
             "a short file is asked whole by a window of one");
    TEST_int(utest_a_short_file_is_read_whole(PAST_START), 0,
             "a short file's read past its start goes as asked");
    TEST_int(utest_a_short_file_is_read_whole(RAISED), 0,
             "a file within a raised prefetch is asked whole in its quanta");
    TEST_int(utest_a_short_file_is_read_whole(LONGER), 0,
             "a file past the prefetch read at its start goes as asked");
    TEST_int(utest_a_short_file_is_read_whole(EXACT), 0,
             "a file of one quantum is asked whole, no byte past it");
    TEST_int(utest_reads_out_of_order_are_served(), 0,
             "a read past the next offset sends the places before it");
    TEST_int(utest_a_stat_of_another_date_closes_the_window(), 0,
             "a stat that stores another date closes the window");
    TEST_int(utest_a_write_closes_the_window(), 0,
             "a write's answer into the asked bytes closes the file's window, "
             "a resource fork's none");
    TEST_int(utest_a_write_past_the_asked_bytes_keeps_the_window(1), 0,
             "a write through past a window's asked bytes keeps it open");
    TEST_int(utest_a_write_past_the_asked_bytes_keeps_the_window(0), 0,
             "a write behind past a window's asked bytes keeps it open");
    TEST_int(utest_a_write_into_the_asked_bytes_closes_the_window(), 0,
             "a write meeting a window's first or last asked byte closes it");
    TEST_int(utest_a_window_asked_to_its_end_closes_at_a_write_past_it(), 0,
             "a window that asked to its file's end closes at a write past it");
    TEST_int(utest_a_write_into_a_place_on_its_way_closes_the_window(), 0,
             "a write meeting an ask on its way closes the window");
    TEST_int(utest_a_change_with_no_node_id_closes_every_window(), 0,
             "a change of a file with no node ID closes every window");
    TEST_int(utest_an_open_of_another_date_closes_the_window(), 0,
             "an open of another date closes the windows, of the same none");
    TEST_int(utest_the_open_gives_the_stamp(0), 0,
             "a fork opened with no stat has the open's stamp");
    TEST_int(utest_the_open_gives_the_stamp(1), 0,
             "a fork whose open answers no date reads as asked");
    TEST_int(utest_an_exchange_ends_the_windows(), 0,
             "an exchange closes the windows of its files");
    TEST_int(utest_a_failed_place_reads_as_asked(), 0,
             "a refused place gives the read none of its bytes");
    TEST_int(utest_a_close_gives_the_reads_up(), 0,
             "a close detaches the window and gives its entry back");
    TEST_int(utest_a_full_ring_reads_as_asked(), 0,
             "with 128 windows taken, a read goes as asked with no lock");
    TEST_int(utest_a_closed_windows_post_claims_none(), 0,
             "a window closed while its post waits claims nothing");
    TEST_int(utest_a_closed_gate_refuses_the_ask(), 0,
             "an ask whose gate reads closed is refused at its slot");
    TEST_int(utest_writes_beside_openings_race_no_length(), 0,
             "a fork's writes beside its windows' openings race no length");
    TEST_int(utest_a_reconnect_closes_every_window(), 0,
             "a reconnect closes every window of its server");
    TEST_int(utest_the_readers_quantum_goes_first(), 0,
             "at an opening the reader's own quantum is first on the wire");
    TEST_int(utest_pieces_read_in_reverse_keep_the_window(), 0,
             "a quantum's pieces read in reverse keep the window open");
    TEST_int(utest_a_file_in_the_kernels_pieces_is_one_ask(), 0,
             "40,000 bytes read in the kernel's pieces are one FPReadExt");
    TEST_int(utest_reads_elsewhere_close_the_window(), 0,
             "reads before the window, past its reach or places close it");
    TEST_int(utest_windows_end_at_their_files_end(4 * QUANTUM), 0,
             "128 files read to an end of four quanta leave a window free");
    TEST_int(utest_windows_end_at_their_files_end(4 * QUANTUM - 4096), 0,
             "128 files read to an end inside a place leave a window free");
    TEST_int(utest_a_read_with_nothing_to_claim_posts_nothing(), 0,
             "a read of a window with every place claimed queues no post");
    TEST_int(utest_a_read_freeing_nothing_takes_no_spare_lock(), 0,
             "a read that frees no place takes no lock of the spare list");
    TEST_int(utest_written_quanta_are_read_back_ahead(), 0,
             "four quanta written are read back ahead with no stat");
    TEST_int(utest_a_length_shown_with_no_window_is_kept(), 0,
             "a length a stat showed with no window reaches the next one");
    TEST_int(utest_a_reader_before_writes_reads_past_the_old_length(), 0,
             "a reader opened before the writes reads past the old length");
    TEST_int(utest_a_failed_make_reads_as_asked(), 0,
             "a reader whose window's make fails reads as asked");
    TEST_int(utest_two_readers_of_one_quantum(0), 0,
             "two readers of one quantum each return their own bytes");
    TEST_int(utest_two_readers_of_one_quantum(1), 0,
             "a reader held before its copy beside a close has its bytes");
    TEST_int(utest_a_refused_claim_is_never_asked(), 0,
             "a claimed place whose send is refused is never asked");
    TEST_int(utest_two_readers_at_claimed_places(), 0,
             "two readers at claimed places, the later refused, both return");
    TEST_int(utest_a_refused_reader_waits_on_no_claim(), 0,
             "a reader whose own send is refused waits on no claim");
    TEST_int(utest_a_close_between_claims_sends_no_more(), 0,
             "a window closed between a reader's sends sends no later claim");
    TEST_int(utest_a_short_place_reads_as_asked(), 0,
             "a place short at kFPNoErr closes the window, read as asked");
    TEST_int(utest_a_metadata_change_closes_nothing(CHANGE_MODE), 0,
             "a change of the file's mode closes no window");
    TEST_int(utest_a_metadata_change_closes_nothing(CHANGE_XATTR), 0,
             "a change of an extended attribute closes no window");
    TEST_int(utest_a_metadata_change_closes_nothing(CHANGE_TIMES), 0,
             "a change of the file's times closes no window");
    TEST_int(utest_no_quantum_is_taken_before_a_reply(), 0,
             "a window's asks take no quantum before their replies");
    TEST_int(utest_a_file_cut_below_its_stamp_ends_the_window(), 0,
             "a file cut below its stamp answers the end and ends the window");
    TEST_int(utest_a_window_says_no_end_below_its_length(), 0,
             "a window says no end below its length, which a write can move");
    TEST_int(utest_a_close_before_the_setup_reads_as_asked(), 0,
             "a window closed before its opener's setup reads as asked");
    TEST_int(utest_a_close_before_the_setup_keeps_its_length(0), 0,
             "a write's close before the opener's setup keeps its length");
    TEST_int(utest_a_close_before_the_setup_keeps_its_length(1), 0,
             "a write's close before a given-back entry's setup keeps it too");
    TEST_int(utest_a_map_holds_no_slide(), 0,
             "the loop held at a quantum's map holds no other reader");
    TEST_int(utest_a_failed_map_reads_as_asked(), 0,
             "a map failed at a place's reply fails that place alone");
    TEST_int(utest_a_window_opened_again_outlives_a_late_detach(), 0,
             "a window opened again in its entry outlives a late detach");
    TEST_int(utest_a_late_reply_in_a_closed_window_gives_its_quantum_back(),
             0, "a late reply in a closed window gives its quantum back");
    TEST_int(utest_a_stat_beside_a_shared_slot_closes_the_window(), 0,
             "a stat beside another node ID's change in its slot closes");
    TEST_int(utest_an_opener_beside_an_exchange_takes_its_new_node_id(1), 0,
             "an opener beside an exchange on Netatalk takes the new node ID");
    TEST_int(utest_an_opener_beside_an_exchange_takes_its_new_node_id(0), 0,
             "an opener beside an exchange elsewhere takes none");
    TEST_int(utest_an_exchange_closes_both_files_windows(), 0,
             "an exchange closes the windows of both its files");
    TEST_int(utest_a_listing_of_another_date_closes_the_window(), 0,
             "a listing's page of another date closes the window");
    TEST_int(utest_a_cut_files_listing_closes_nothing(), 0,
             "a cut file's listing of the same values closes nothing");
    TEST_int(utest_a_quantum_goes_back_after_its_give_up(), 0,
             "a closed window's quantum goes back after its give-up");
    TEST_int(utest_a_close_during_a_readers_send_frees_before_its_wait(), 0,
             "a close in a reader's send gives quanta back before its wait");
    TEST_int(utest_a_forgotten_fork_reads_none_of_its_window(), 0,
             "a fork a new session forgot reads none of its window");
    TEST_int(utest_a_reconnects_close_gives_the_quanta_back(), 0,
             "a window a reconnect closed gives its quanta back");
    TEST_int(utest_a_read_in_the_ends_gap_waits_for_the_next_connection(), 0,
             "a read refused in the end's gap waits for the next connection");
    TEST_int(utest_a_place_an_end_failed_reads_from_the_reconnect(), 0,
             "a place an end failed is read from the reconnect, not EIO");
    TEST_int(utest_an_expired_place_fails_its_read(), 0,
             "an expired place fails its read, and the next reconnects");
    TEST_int(utest_an_expired_place_fails_a_read_across_two(), 0,
             "an expired place fails a read across two, its second refused");
    TEST_int(utest_a_place_cut_mid_reply_gives_none_of_its_bytes(), 0,
             "a place cut mid-reply gives the read none of its bytes");
    TEST_int(utest_a_status_beside_a_held_window_and_turn_returns(), 0,
             "a status beside a held window's lock and fork's turn returns");
    TEST_int(utest_a_windows_requests_are_quanta(), 0,
             "a window's requests are quanta, from the read that opens it");
    TEST_int(utest_each_reply_read_asks_two_more_quanta(), 0,
             "each reply a reader reads lets its window ask two more quanta");
    TEST_int(utest_a_window_grows_by_the_replies_read(3), 0,
             "a window grows by the replies read, not the reads: three reads");
    TEST_int(utest_a_window_grows_by_the_replies_read(4), 0,
             "a window grows by the replies read, not the reads: four reads");
    TEST_int(utest_a_large_read_opens_a_window(), 0,
             "a read of 64 KiB opens a window at once, wherever it starts");
    TEST_int(utest_a_read_of_a_whole_file_opens_no_window(), 0,
             "a read that reaches the length shown opens no window");
    TEST_int(utest_a_length_past_off_t_opens_no_window(), 0,
             "a length past every off_t opens no window, each read as asked");
    TEST_int(utest_a_window_ends_at_the_length_shown(), 0,
             "a window's last request reaches a byte past the length shown");
    TEST_int(utest_a_window_serves_smaller_reads(), 0,
             "a window serves smaller reads, no byte asked twice");
    TEST_int(utest_a_range_read_twice_keeps_its_request(), 0,
             "a range read twice keeps its request in the window");
    TEST_int(utest_a_windows_reads_ask_for_the_quantum(), 0,
             "a window's reads ask for the server's quantum");
    TEST_int(utest_a_window_asks_for_the_quantum_of_the_moment(), 0,
             "a window's reads ask for the quantum of the moment");
    TEST_int(utest_a_window_of_one_keeps_one_quantum_on_its_way(), 0,
             "a window of one keeps one quantum on its way");
    TEST_int(utest_the_most_reads_are_kept_on_their_way(), 0,
             "a mount set to the most reads keeps that many on their way");
    TEST_int(utest_reading_the_start_asks_for_no_more(), 0,
             "a program reading a file's start asks for no more");
#if O_DIRECT
    TEST_int(utest_direct_reads_read_no_window(), 0,
             "a fork opened with O_DIRECT reads as it is asked");
#endif
    TEST_int(utest_a_read_at_the_end_asks_the_server(), 0,
             "a read at the end a window saw asks the server again");
    TEST_int(utest_a_refused_quantum_is_the_readers(), 0,
             "a quantum the server refuses ahead is the reader's to ask");
    TEST_int(utest_a_read_after_one_that_failed_opens_no_window(), 0,
             "a read after one that failed opens no window");
    TEST_int(utest_the_window_follows_the_file(CHANGED, 0), 0,
             "a fresh stat of another date closes the window");
    TEST_int(utest_the_window_follows_the_file(RESIZED, 0), 0,
             "a fresh stat of another length closes the window");
    TEST_int(utest_the_window_follows_the_file(0, 0), 0,
             "a fresh stat of the same values keeps the window");
    TEST_int(utest_the_window_follows_the_file(CHANGED, LISTED), 0,
             "a listing of another date closes the window");
    TEST_int(utest_the_window_follows_the_file(0, LISTED), 0,
             "a listing of the same values keeps the window");
    TEST_int(utest_the_window_follows_the_file(CHANGED, SPELLED), 0,
             "a stat under another spelling closes the window by node ID");
    TEST_int(utest_the_window_follows_the_file(CHANGED, AWAY), 0,
             "a stat after the record's life of another date closes it");
    TEST_int(utest_the_window_follows_the_file(0, AWAY), 0,
             "a stat after the record's life of the same values keeps it");
    TEST_int(utest_a_record_of_another_object_keeps_the_window(ANOTHER), 0,
             "a record of another object at the name keeps the window");
    TEST_int(utest_a_record_of_another_object_keeps_the_window(NOTHING), 0,
             "a stat that finds nothing at the name keeps the window");
    TEST_int(utest_a_record_of_another_object_keeps_the_window(FOLDER), 0,
             "a folder's record at the name keeps the window");
    TEST_int(utest_a_longer_files_window_opens_with_four_quanta(), 0,
             "a file past the prefetch opens its window with four quanta");
    TEST_int(utest_a_reopened_window_asks_four_quanta(), 0,
             "a window another thread closed reopens with four quanta");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY | O_SYNC, 0, "/file"), 0,
             "a write through another fork ends the windows");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY, 0, "/file"), 0,
             "a write behind through another fork ends the windows");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY, 1, "/file"), 0,
             "on an Apple server a reader beside a writer flushes it first");
    TEST_int(utest_an_apple_write_past_the_asked_bytes_closes_the_window(), 0,
             "on an Apple server a write past the asked bytes closes too");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY | O_SYNC, 0, "/FILE"), 0,
             "a write through another spelling ends the windows");
    TEST_int(utest_a_write_ends_the_windows(O_WRONLY, 0, "/FILE"), 0,
             "a write behind through another spelling ends the windows");
    TEST_int(utest_a_window_follows_the_flush(1, 0), 0,
             "on an Apple server a late reader reads as asked behind a flush");
    TEST_int(utest_a_window_follows_the_flush(0, 1), 0,
             "on an Apple server 64 KiB beside a writer go as asked, no window");
    TEST_int(utest_a_write_waits_for_no_reader(), 0,
             "a write to a file waits for no reader of it");
    TEST_int(utest_a_read_ahead_that_fails_keeps_the_bytes_right(), 0,
             "a window's done places read on a sleeping session give bytes");
    TEST_int(utest_a_closed_windows_late_replies_take_no_quanta(), 0,
             "a closed window's asked places take no quantum at late replies");
    TEST_int(utest_a_read_under_the_mark_sends_the_places_before_it(), 0,
             "under a suspend's mark a read past the next offset sends first");
    TEST_int(utest_an_ask_claimed_before_the_mark_is_refused_after_it(0), 0,
             "an ask claimed before a suspend's mark is refused after it");
    TEST_int(utest_an_ask_claimed_before_the_mark_is_refused_after_it(1), 0,
             "an ask claimed before a suspend's mark is refused in its tail");
    TEST_int(utest_a_window_detached_beside_a_place_wait_goes_back_after_it(),
             0, "a window detached beside a place wait goes back after it");
    TEST_int(utest_a_full_replay_cache_asks_for_less(), 0,
             "a full replay cache has the deferred sender wait, not the read");
    TEST_int(utest_a_close_beside_three_places_gives_its_entry_back_once(), 0,
             "a close beside asked, claimed and receiving places gives back");
    TEST_int(utest_an_opening_beside_a_reconnect_keeps_no_old_quantum(0), 0,
             "a window opened before a reconnect's gates is closed by them");
    TEST_int(utest_an_opening_beside_a_reconnect_keeps_no_old_quantum(1), 0,
             "a window opened after a reconnect's gates has its quantum");
    TEST_int(utest_old_quantum_asks_reach_no_reconnected_connection(), 0,
             "asks of the old quantum reach no connection a reconnect made");
    TEST_int(utest_a_sent_claim_outlives_its_forks_free(BY_RELEASE), 0,
             "a release beside a claim the deferred sender sent gives it up");
    TEST_int(utest_a_sent_claim_outlives_its_forks_free(BY_UNMOUNT), 0,
             "an unmount beside a claim the deferred sender sent gives it up");
    TEST_int(utest_a_quantum_past_the_cap_is_unmapped_unlocked(BY_SLIDE), 0,
             "a slide held at its unmap past the cap holds no window's lock");
    TEST_int(utest_a_quantum_past_the_cap_is_unmapped_unlocked(BY_DETACH), 0,
             "a read elsewhere held at its unmap holds no fork's lock");
    TEST_int(utest_a_quantum_past_the_cap_is_unmapped_unlocked(BY_ACT), 0,
             "the deferred sender held at its unmap holds no window's lock");
    TEST_int(utest_a_quantum_past_the_cap_is_unmapped_unlocked(BY_CLAIM), 0,
             "a claim's end held at its unmap holds no window's lock");
    TEST_int(utest_a_quantum_past_the_cap_is_unmapped_unlocked(BY_REOPEN), 0,
             "a detach held at its unmap holds no lock of the window opened");
    TEST_int(utest_an_exchange_under_another_spelling_moves_the_window(), 0,
             "an exchange under another spelling moves the window's node ID");
    TEST_int(utest_an_out_of_order_places_late_reply_takes_no_quantum(), 0,
             "a late reply of a place an out-of-order read sent takes none");
    return test_tap_finish();
}
