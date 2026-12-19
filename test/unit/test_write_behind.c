/*
 *  test_write_behind.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of the completion port, the deferred sender, a fork's
 *        send turn, the write-behind ring and a copy's reopen beside a reader
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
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
#include "lib/client.h"
#include "lib/did.h"
#include "lib/dsi.h"
#include "lib/forklist.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "lib/rings.h"
#include "lib/turn.h"
#include "lib/utils.h"
#include "ring_helpers.h"
#include "tap.h"

/* The least length the client has the server copy */
#define COPIED (1024U * 1024U)
/* ThreadSanitizer keeps four accesses a word, so one copy's race can lose
 * its reader's load among them: a case makes this many copies */
#define REOPENS 16U
/* The tries that race a holder's takes and releases */
#define RACED_ROUNDS 2000U

/* The points' state; the points take its lock inside the turn's mutex and
 * the state lock. */
static pthread_mutex_t points_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t points_cond = PTHREAD_COND_INITIALIZER;
static unsigned int turn_waits;   /* takes that found the turn not free */
static unsigned int port_waits;   /* the port's takes that found no post */
static unsigned int end_stores;   /* live connections' ends stored */
static const void *failing_ring;  /* the ring whose entries' makes fail */
static int points_given_up;       /* a failed case let its waits go */
static int sender_failure;        /* the deferred sender's makes' answer */
static unsigned int sender_makes; /* the deferred sender's makes */
static unsigned int acts;         /* its posts taken, each before its act */
static int holding_acts;          /* it waits before each act */
static unsigned int stops;        /* the deferred senders stopped */
static pthread_t stopper;         /* the thread of the last stop */
static char warning[MAX_ERROR_LEN]; /* the last warning logged */
static char logged[4096];         /* the case's log lines, each ended by '\n' */
/* The arrivals at each point a write case watches */
static unsigned int counts[AFPC_POINT_MANAGER_RELEASE + 1];
static int hold_point = -1;       /* the point a thread is held at, or -1 */
static const void *hold_object;   /* its object there, or NULL for any */
static int hold_open;             /* the hold has been let go */
static const void *refusing;      /* the fork whose sends a point refuses */
static int refusing_all;          /* every fork's sends are refused */
/* Quanta mapped and unmapped, by atomics: the loop's take maps with no lock */
static unsigned int maps;
static unsigned int unmaps;

/*!
 * @brief Keep a log message where it is a warning, and swallow every other
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  the message's level
 * @param[in] message   the message
 */
static void keep_warning(void *priv, enum logtypes logtype, int loglevel,
                         const char *message)
{
    size_t used;
    (void) priv;
    (void) logtype;
    pthread_mutex_lock(&points_lock);

    if (loglevel == LOG_WARNING) {
        snprintf(warning, sizeof(warning), "%s", message);
    }

    used = strlen(logged);

    if (loglevel <= LOG_INFO && used < sizeof(logged) - 1) {
        snprintf(logged + used, sizeof(logged) - used, "%s\n", message);
    }

    pthread_mutex_unlock(&points_lock);
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = keep_warning,
};

/*!
 * @brief The program's test points
 *
 * A stop ends every hold of the deferred sender, so its join returns.
 *
 * @param[in] point   the point reached
 * @param[in] object  the point's object
 * @returns 1 for a make of the failing ring's entry and a refused fork's send,
 *          the deferred sender's failure for its make, else 0
 */
static int test_points(enum afpc_point point, void *object)
{
    int answer = 0;
    __atomic_add_fetch(&maps, point == AFPC_POINT_QUANTUM_MAP,
                       __ATOMIC_RELAXED);
    __atomic_add_fetch(&unmaps, point == AFPC_POINT_QUANTUM_UNMAP,
                       __ATOMIC_RELAXED);

    if (point == AFPC_POINT_QUANTUM_TAKE || point == AFPC_POINT_QUANTUM_MAP
            || point == AFPC_POINT_QUANTUM_UNMAP
            || point == AFPC_POINT_SEND_FIRST_TEST
            || point == AFPC_POINT_SEND_STATE
            || point == AFPC_POINT_SEND_RESERVED) {
        return 0;
    }

    pthread_mutex_lock(&points_lock);
    turn_waits += point == AFPC_POINT_TURN_WAIT;
    port_waits += point == AFPC_POINT_PORT_TAKE;
    end_stores += point == AFPC_POINT_END_WOKE;
    sender_makes += point == AFPC_POINT_SENDER_MAKE;
    acts += point == AFPC_POINT_PORT_ACT;

    if ((unsigned int) point < sizeof(counts) / sizeof(counts[0])) {
        counts[point]++;
    }

    if (point == AFPC_POINT_PORT_TAKE) {
        note_port_take(object);
    } else if (point == AFPC_POINT_ENTRY_MAKE) {
        answer = object == failing_ring;
    } else if (point == AFPC_POINT_SENDER_MAKE) {
        answer = sender_failure;
    } else if (point == AFPC_POINT_BEHIND_SEND) {
        answer = refusing_all || object == refusing;
    } else if (point == AFPC_POINT_SENDER_STOP) {
        note_sender_stop();
        stops++;
        stopper = pthread_self();
        holding_acts = 0;
        hold_open = 1;
    }

    pthread_cond_broadcast(&points_cond);

    while (((point == AFPC_POINT_PORT_ACT && holding_acts)
            || ((int) point == hold_point && !hold_open
                && (!hold_object || hold_object == object)))
            && !points_given_up) {
        pthread_cond_wait(&points_cond, &points_lock);
    }

    pthread_mutex_unlock(&points_lock);
    return answer;
}

/*!
 * @brief Hold the next threads that reach a point, until let go
 *
 * @param[in] point   the point
 * @param[in] object  the point's object to hold at, or NULL for any
 */
static void hold_at(enum afpc_point point, const void *object)
{
    pthread_mutex_lock(&points_lock);
    hold_point = (int) point;
    hold_object = object;
    hold_open = 0;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Let the threads held at the case's point go
 */
static void let_go(void)
{
    pthread_mutex_lock(&points_lock);
    hold_open = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Refuse a fork's sends of its bytes, as a final refusal, or none
 *
 * @param[in] fp  the fork, or NULL
 */
static void refuse_sends(const struct afp_file_info *fp)
{
    pthread_mutex_lock(&points_lock);
    refusing = fp;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Have the deferred sender's makes answer an error number, or none
 *
 * @param[in] error  the error number, or 0
 */
static void fail_sender_makes(int error)
{
    pthread_mutex_lock(&points_lock);
    sender_failure = error;
    pthread_mutex_unlock(&points_lock);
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
 * @brief A count of the points, read under their lock
 *
 * @param[in] counter  the count
 * @returns its value
 */
static unsigned int points_count(const unsigned int *counter)
{
    unsigned int count;
    pthread_mutex_lock(&points_lock);
    count = *counter;
    pthread_mutex_unlock(&points_lock);
    return count;
}

/*!
 * @brief Whether one deferred sender has stopped, on a thread
 *
 * @param[in] thread  the thread
 * @returns 1 where it has, else 0
 */
static int stopped_once_by(pthread_t thread)
{
    int once;
    pthread_mutex_lock(&points_lock);
    once = stops == 1 && pthread_equal(stopper, thread);
    pthread_mutex_unlock(&points_lock);
    return once;
}

/*!
 * @brief Whether the last warning logged holds a text
 *
 * @param[in] text  the text
 * @returns 1 where it does, else 0
 */
static int warned(const char *text)
{
    int found;
    pthread_mutex_lock(&points_lock);
    found = strstr(warning, text) != NULL;
    pthread_mutex_unlock(&points_lock);
    return found;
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
 * @brief Start a case's counts of the points, and its last warning
 */
static void reset_points(void)
{
    pthread_mutex_lock(&points_lock);
    turn_waits = 0;
    port_waits = 0;
    points_given_up = 0;
    sender_makes = 0;
    acts = 0;
    stops = 0;
    warning[0] = '\0';
    logged[0] = '\0';
    memset(counts, 0, sizeof(counts));
    hold_point = -1;
    hold_object = NULL;
    hold_open = 0;
    refusing = NULL;
    refusing_all = 0;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Let every wait for the takes go, as the case has failed
 */
static void give_up_points(void)
{
    pthread_mutex_lock(&points_lock);
    points_given_up = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Wait until a count of the points reaches a value
 *
 * @param[in] counter  a count written under the points' lock
 * @param[in] count    the value
 * @returns 0 once it has, -1 at the dead wait or once the case gave up
 */
static int await_point_count(const unsigned int *counter, unsigned int count)
{
    struct timespec dead;
    int waited = 0;
    int ret;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (*counter < count && !points_given_up && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    ret = *counter >= count ? 0 : -1;
    pthread_mutex_unlock(&points_lock);
    return ret;
}

/*!
 * @brief Wait until this many takes have found the turn not free
 *
 * @param[in] count  the takes
 * @returns 0 once they have, -1 at the dead wait or once the case gave up
 */
static int await_turn_waits(unsigned int count)
{
    return await_point_count(&turn_waits, count);
}

/*!
 * @brief A try of a held turn marks it passed, and the release that frees
 *        the turn returns the mark once
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_try_of_a_held_turn_marks_it_passed(void)
{
    struct afp_turn turn;
    int ret = 0;
    afp_turn_make(&turn);
    afp_turn_take(&turn);

    if (afp_turn_try(&turn)) {
        ret = 1;
    } else if (afp_turn_release(&turn) != 1) {
        ret = 2;
    } else {
        afp_turn_take(&turn);

        if (afp_turn_release(&turn) != 0) {
            ret = 3;
        } else if (!afp_turn_try(&turn)) {
            ret = 4;
        } else if (afp_turn_release(&turn) != 0) {
            ret = 5;
        }
    }

    afp_turn_destroy(&turn);
    return ret;
}

/* A turn whose holder's takes and releases a trier races */
struct raced_turn {
    struct afp_turn turn;
    pthread_mutex_t lock;
    pthread_cond_t first;
    unsigned int failed;    /*!< the tries that found the turn taken */
    int tried;              /*!< the first try has run, under the lock */
};

/*!
 * @brief Try the turn, letting each try that takes it go at once
 *
 * @param[in,out] arg  the raced turn
 * @returns NULL
 */
static void *try_the_turn(void *arg)
{
    struct raced_turn *r = arg;

    for (unsigned int i = 0; i < RACED_ROUNDS; i++) {
        if (afp_turn_try(&r->turn)) {
            (void) afp_turn_release(&r->turn);
        } else {
            r->failed++;
        }

        if (i == 0) {
            pthread_mutex_lock(&r->lock);
            r->tried = 1;
            pthread_cond_signal(&r->first);
            pthread_mutex_unlock(&r->lock);
        }

        sched_yield();
    }

    return NULL;
}

/*!
 * @brief Tries against a holder's releases lose no pass
 *
 * Run under ThreadSanitizer, which reports a mark the release reads outside
 * the turn's mutex.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_tries_against_releases_lose_no_pass(void)
{
    struct raced_turn r;
    unsigned int passes = 0;
    pthread_t trier;
    int ret = 0;
    memset(&r, 0, sizeof(r));
    afp_turn_make(&r.turn);
    pthread_mutex_init(&r.lock, NULL);
    pthread_cond_init(&r.first, NULL);
    /* The first try meets the turn held, whatever the threads' timing. */
    afp_turn_take(&r.turn);

    if (pthread_create(&trier, NULL, try_the_turn, &r) != 0) {
        (void) afp_turn_release(&r.turn);
        pthread_cond_destroy(&r.first);
        pthread_mutex_destroy(&r.lock);
        afp_turn_destroy(&r.turn);
        return 1;
    }

    pthread_mutex_lock(&r.lock);

    while (!r.tried) {
        pthread_cond_wait(&r.first, &r.lock);
    }

    pthread_mutex_unlock(&r.lock);
    passes += (unsigned int) afp_turn_release(&r.turn);

    /* The holder yields inside each hold, so tries meet it on one CPU. */
    for (unsigned int i = 0; i < RACED_ROUNDS; i++) {
        afp_turn_take(&r.turn);
        sched_yield();
        passes += (unsigned int) afp_turn_release(&r.turn);
        sched_yield();
    }

    pthread_join(trier, NULL);
    afp_turn_take(&r.turn);

    if (afp_turn_release(&r.turn) != 0) {
        ret = 2;
    } else if (r.failed == 0) {
        ret = 3;
    } else if (passes == 0) {
        ret = 4;
    }

    pthread_cond_destroy(&r.first);
    pthread_mutex_destroy(&r.lock);
    afp_turn_destroy(&r.turn);
    return ret;
}

/* A turn that a holder H releases to a taker D waiting for it */
struct handed_turn {
    struct afp_turn turn;
    unsigned int holders;   /*!< raised and lowered inside each hold */
    int overlapped;         /*!< a hold began inside another */
    int releasing;          /*!< D is letting its hold go */
    int passed;             /*!< D's release's answer */
};

/*!
 * @brief Count a hold as it begins, noting one that begins inside another
 *
 * @param[in,out] h  the handed turn
 */
static void begin_hold(struct handed_turn *h)
{
    if (__atomic_add_fetch(&h->holders, 1, __ATOMIC_ACQ_REL) > 1) {
        __atomic_store_n(&h->overlapped, 1, __ATOMIC_RELAXED);
    }
}

/*!
 * @brief Count a hold out as it ends
 *
 * @param[in,out] h  the handed turn
 */
static void end_hold(struct handed_turn *h)
{
    __atomic_sub_fetch(&h->holders, 1, __ATOMIC_ACQ_REL);
}

/*!
 * @brief D: take the turn, and hold it until H's take waits for it
 *
 * @param[in,out] arg  the handed turn
 * @returns NULL
 */
static void *take_after_a_wait(void *arg)
{
    struct handed_turn *h = arg;
    afp_turn_take(&h->turn);
    begin_hold(h);
    (void) await_turn_waits(2);
    end_hold(h);
    __atomic_store_n(&h->releasing, 1, __ATOMIC_RELEASE);
    h->passed = afp_turn_release(&h->turn);
    return NULL;
}

/*!
 * @brief A release with a waiter hands the turn to it, and the release that
 *        frees the turn returns a try's pass once
 *
 * H holds while D waits; H releases, tries at once, and takes, waiting
 * behind D, which holds until H's take waits.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_released_turn_goes_to_its_waiter(void)
{
    struct handed_turn h;
    pthread_t d;
    int ret = 0;
    memset(&h, 0, sizeof(h));
    afp_turn_make(&h.turn);
    reset_points();
    afp_turn_take(&h.turn);

    if (pthread_create(&d, NULL, take_after_a_wait, &h) != 0) {
        afp_turn_release(&h.turn);
        afp_turn_destroy(&h.turn);
        return 1;
    }

    if (await_turn_waits(1) != 0) {
        ret = 2;
        give_up_points();
        afp_turn_release(&h.turn);
    } else if (afp_turn_release(&h.turn) != 0) {
        ret = 3;
        give_up_points();
    } else if (afp_turn_try(&h.turn)) {
        ret = 4;
        give_up_points();
        afp_turn_release(&h.turn);
    } else {
        afp_turn_take(&h.turn);
        begin_hold(&h);

        if (!__atomic_load_n(&h.releasing, __ATOMIC_ACQUIRE)) {
            ret = 5;
        }

        end_hold(&h);

        if (afp_turn_release(&h.turn) != 1 && ret == 0) {
            ret = 6;
        }

        afp_turn_take(&h.turn);

        if (afp_turn_release(&h.turn) != 0 && ret == 0) {
            ret = 7;
        }
    }

    pthread_join(d, NULL);

    if (ret == 0 && h.passed != 0) {
        ret = 8;
    } else if (ret == 0 && __atomic_load_n(&h.overlapped, __ATOMIC_RELAXED)) {
        ret = 9;
    }

    afp_turn_destroy(&h.turn);
    return ret;
}

/* Posts of a window's, a write-behind entry's and another entry's numbers */
#define WINDOW_POST 5U
#define WRITE_POST (AFP_POST_BEHIND + 2U)
#define OTHER_WRITE_POST (AFP_POST_BEHIND + 72U)

/*!
 * @brief Posts queued on an idle port are taken in their order
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_posts_are_taken_in_their_order(void)
{
    struct afp_server *server = afp_server_init(NULL);
    struct dsi_post window;
    struct dsi_post write;
    struct dsi_post *set[2] = { &window, &write };
    int ret = 0;

    if (!server) {
        return 1;
    }

    afpc_dsi_post_init(&window, WINDOW_POST);
    afpc_dsi_post_init(&write, WRITE_POST);
    afpc_dsi_post_queue(server, &set[0], 1);
    afpc_dsi_post_queue(server, &set[1], 1);

    if (afpc_dsi_port_take(server) != (int) WINDOW_POST) {
        ret = 2;
    } else if (afpc_dsi_port_take(server) != (int) WRITE_POST) {
        ret = 3;
    }

    afp_server_release(server);
    return ret;
}

/*!
 * @brief A post queued twice keeps its first place, and one taken goes on the
 *        list again
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_post_queued_twice_keeps_its_place(void)
{
    struct afp_server *server = afp_server_init(NULL);
    struct dsi_post window;
    struct dsi_post write;
    struct dsi_post *set[2] = { &write, &window };
    int ret = 0;

    if (!server) {
        return 1;
    }

    afpc_dsi_post_init(&window, WINDOW_POST);
    afpc_dsi_post_init(&write, WRITE_POST);
    afpc_dsi_post_queue(server, &set[1], 1);
    afpc_dsi_post_queue(server, set, 2);

    if (server->port.posts != 2) {
        ret = 2;
    } else if (afpc_dsi_port_take(server) != (int) WINDOW_POST) {
        ret = 3;
    } else {
        afpc_dsi_post_queue(server, &set[1], 1);

        if (server->port.posts != 3) {
            ret = 4;
        } else if (afpc_dsi_port_take(server) != (int) WRITE_POST
                   || afpc_dsi_port_take(server) != (int) WINDOW_POST) {
            ret = 5;
        }
    }

    afp_server_release(server);
    return ret;
}

/*!
 * @brief The drop after a refused send takes the write-behind entries' posts
 *        off the port alone, each counted as taken
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_drop_keeps_the_windows_and_the_servers_posts(void)
{
    struct afp_server *server = afp_server_init(NULL);
    struct dsi_post window;
    struct dsi_post write;
    struct dsi_post other;
    struct dsi_post *set[4] = { &write, &window, NULL, &other };
    int ret = 0;

    if (!server) {
        return 1;
    }

    afpc_dsi_post_init(&window, WINDOW_POST);
    afpc_dsi_post_init(&write, WRITE_POST);
    afpc_dsi_post_init(&other, OTHER_WRITE_POST);
    set[2] = &server->post;

    for (unsigned int i = 0; i < 4; i++) {
        afpc_dsi_post_queue(server, &set[i], 1);
    }

    afpc_dsi_port_drop(server, AFP_POST_BEHIND, AFP_POST_SERVER);

    if (server->port.posts != 4 || server->port.pops != 2) {
        ret = 2;
    } else if (afpc_dsi_port_take(server) != (int) WINDOW_POST
               || afpc_dsi_port_take(server) != (int) AFP_POST_SERVER) {
        ret = 3;
    } else if (write.queued || other.queued) {
        ret = 4;
    }

    afp_server_release(server);
    return ret;
}

/*!
 * @brief An arm on a call that is done queues its post at once, and one on a
 *        call under way is queued by the call's reply
 *
 * @param[in] done  1 for the call done first, 0 for its reply held
 * @returns 0, or the number of the step that failed
 */
static int utest_an_armed_post_is_queued_at_its_calls_end(int done)
{
    struct afp_fake_server fake;
    struct afp_call call;
    struct afp_dirent e;
    struct dsi_post post;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.hold = done ? 0 : afpGetFileDirParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    afpc_dsi_post_init(&post, WRITE_POST);

    if (afp_getfiledirparms_ask(&fake.volume, AFP_ROOT_DID, kFPNodeIDBit,
                                kFPNodeIDBit, "file", &call, &e) != 0) {
        ret = 2;
    } else if (done && afp_call_wait(&call) != 0) {
        ret = 3;
    } else if (!done && afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    } else {
        afp_post_arm(&post, &call);

        if (fake.server->port.posts != (uint64_t) done) {
            ret = 5;
        }

        afp_fake_server_release(&fake);

        if (afp_call_wait(&call) != 0 && ret == 0) {
            ret = 6;
        } else if (ret == 0 && (fake.server->port.posts != 1
                                || afpc_dsi_port_take(fake.server)
                                != (int) WRITE_POST)) {
            ret = 7;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The disarm at a turn's take leaves a call's reply nothing to queue,
 *        and the test that disarms answers the calls done and their results
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_disarmed_post_is_queued_by_no_reply(void)
{
    struct afp_fake_server fake;
    struct afp_call call;
    struct afp_call *calls[1] = { &call };
    struct afp_dirent e;
    struct dsi_post post;
    int results[1] = { -1 };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.hold = afpGetFileDirParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    afpc_dsi_post_init(&post, WRITE_POST);

    if (afp_getfiledirparms_ask(&fake.volume, AFP_ROOT_DID, kFPNodeIDBit,
                                kFPNodeIDBit, "file", &call, &e) != 0) {
        ret = 2;
    } else if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else {
        afp_post_arm(&post, &call);

        if (afp_calls_done(&post, calls, 1, results) != 0) {
            ret = 4;
        }

        afp_fake_server_release(&fake);

        if (afp_call_wait(&call) != 0 && ret == 0) {
            ret = 5;
        } else if (ret == 0 && fake.server->port.posts != 0) {
            ret = 6;
        } else if (ret == 0 && (afp_calls_done(&post, calls, 1, results) != 1
                                || results[0] != 0)) {
            ret = 7;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/* A thread's two takes of a port, and its return */
struct port_taker {
    struct afp_server *server;
    int taken[2];
    int returned;   /*!< under points_lock */
};

/*!
 * @brief Take the port twice, as the deferred sender does
 *
 * @param[in,out] arg  the taker
 * @returns NULL
 */
static void *take_twice(void *arg)
{
    struct port_taker *t = arg;
    t->taken[0] = afpc_dsi_port_take(t->server);
    t->taken[1] = afpc_dsi_port_take(t->server);
    pthread_mutex_lock(&points_lock);
    t->returned = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief Wait, under the dead wait, until a taker has returned
 *
 * @param[in] t  the taker
 * @returns 0 once it has, -1 at the dead wait
 */
static int await_taker(struct port_taker *t)
{
    struct timespec dead;
    int waited = 0;
    int returned;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!t->returned && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    returned = t->returned;
    pthread_mutex_unlock(&points_lock);
    return returned ? 0 : -1;
}

/*!
 * @brief A take waiting on an empty port is woken by a post, and the port's
 *        close ends the take that waits next
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_waiting_take_ends_at_a_post_and_at_the_close(void)
{
    struct afp_server *server = afp_server_init(NULL);
    struct port_taker t;
    struct dsi_post window;
    struct dsi_post *post = &window;
    pthread_t taker;
    int ret = 0;

    if (!server) {
        return 1;
    }

    memset(&t, 0, sizeof(t));
    t.server = server;
    afpc_dsi_post_init(&window, WINDOW_POST);
    reset_points();

    if (pthread_create(&taker, NULL, take_twice, &t) != 0) {
        afp_server_release(server);
        return 2;
    }

    if (await_point_count(&port_waits, 1) != 0) {
        ret = 3;
    } else {
        afpc_dsi_post_queue(server, &post, 1);

        if (await_point_count(&port_waits, 2) != 0) {
            ret = 4;
        }
    }

    afpc_dsi_port_close(server);

    if (await_taker(&t) != 0) {
        return 5;
    }

    pthread_join(taker, NULL);

    if (ret == 0 && (t.taken[0] != (int) WINDOW_POST || t.taken[1] != -1)) {
        ret = 6;
    }

    afp_server_release(server);
    return ret;
}

/* A server copy, and a reader of its destination beside it */
struct copy_reader {
    struct afp_fake_server *fake;
    struct afp_file_info *in;
    struct afp_file_info *out;
    struct afp_file_info *writer;   /*!< another file's, closed and reopened */
    ssize_t copied;
    int stop;               /*!< the copy has returned */
};

/*!
 * @brief Copy the source over the destination on the server
 *
 * @param[in,out] arg  the copy
 * @returns NULL
 */
static void *copy_on_server(void *arg)
{
    struct copy_reader *r = arg;
    r->copied = ml_copy_range_within(&r->fake->volume, r->in, 0, r->out, 0,
                                     COPIED, SIZE_MAX);
    return NULL;
}

/*!
 * @brief Read 64 KiB at the destination's start until the copy returns
 *
 * @param[in,out] arg  the reader
 * @returns NULL
 */
static void *read_the_start(void *arg)
{
    static char buf[64 * 1024];
    struct copy_reader *r = arg;
    int eof;

    while (!__atomic_load_n(&r->stop, __ATOMIC_ACQUIRE)) {
        (void) ml_read(&r->fake->volume, buf, sizeof(buf), 0, r->out, &eof);
        sched_yield();
    }

    return NULL;
}

/*!
 * @brief Close and reopen a writer of another file until the copy returns,
 *        each close and open walking the listed forks for the writers' gates
 *
 * @param[in,out] arg  the reader's copy, with the writer open
 * @returns NULL
 */
static void *reopen_a_writer(void *arg)
{
    struct copy_reader *r = arg;

    while (r->writer && !__atomic_load_n(&r->stop, __ATOMIC_ACQUIRE)) {
        ml_close(&r->fake->volume, r->writer);
        fork_record_put(r->writer);

        if (ml_open(&r->fake->volume, "/other", O_RDWR, &r->writer) != 0) {
            r->writer = NULL;
        }

        sched_yield();
    }

    return NULL;
}

/*!
 * @brief Copy on the server, a reader of the destination and a writer of
 *        another file started inside the copy, in a session of its own
 *
 * @returns 0, or the number of the step that failed
 */
static int copy_beside_a_reader(void)
{
    static char buf[64 * 1024];
    struct afp_fake_server fake;
    struct copy_reader r;
    pthread_t copier;
    pthread_t reader;
    pthread_t reopener;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&r, 0, sizeof(r));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.read_file = 1;
    fake.data_length = COPIED;
    fake.hold = afpCopyFile;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    /* A copy through the client moves 16 quanta, less than COPIED. */
    fake.server->quantum = 32U * 1024U;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.server->flags = kSupportsCopyfile;
    r.fake = &fake;

    /* A mount that writes behind walks the gates at a writer's open and
     * close. */
    if (ml_start_deferred_sender(&fake.volume, 0, 4, 1) != 0
            || ml_open(&fake.volume, "/source", O_RDONLY, &r.in) != 0
            || ml_open(&fake.volume, "/target", O_RDWR | O_CREAT, &r.out)
            != 0
            || ml_open(&fake.volume, "/other", O_RDWR, &r.writer) != 0) {
        ret = 2;
    } else {
        /* The copy reads the source's parameters, then the target's, which
         * a new file has empty; the fake gives every open one length. */
        fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));
        r.out->size = 0;

        if (pthread_create(&copier, NULL, copy_on_server, &r) != 0) {
            ret = 3;
        } else {
            /* Started while the held copy has the fork closed, the reader
             * shares no lock with the reopen before its first load. */
            if (afp_fake_server_wait_held(&fake) != 0) {
                ret = 4;
            } else if (pthread_create(&reader, NULL, read_the_start, &r)
                       != 0) {
                ret = 5;
            } else if (pthread_create(&reopener, NULL, reopen_a_writer, &r)
                       != 0) {
                ret = 8;
            }

            afp_fake_server_release(&fake);
            pthread_join(copier, NULL);

            if (ret == 0 || ret == 8) {
                __atomic_store_n(&r.stop, 1, __ATOMIC_RELEASE);
                pthread_join(reader, NULL);
            }

            if (ret == 0) {
                pthread_join(reopener, NULL);
            }
        }
    }

    if (ret == 0 && r.copied != (ssize_t) COPIED) {
        ret = 6;
    } else if (ret == 0 && ml_read(&fake.volume, buf, sizeof(buf), 0, r.out,
                                   &eof) != (int) sizeof(buf)) {
        ret = 7;
    }

    if (r.writer) {
        ml_close(&fake.volume, r.writer);
        fork_record_put(r.writer);
    }

    if (r.out) {
        ml_close(&fake.volume, r.out);
        fork_record_put(r.out);
    }

    if (r.in) {
        ml_close(&fake.volume, r.in);
        fork_record_put(r.in);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A server copy's reopen of its destination races no reader of it
 *
 * The receiving thread stores the reopened fork's number, session, node ID
 * and length while a reader and the gate walks read them; for ThreadSanitizer.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_copys_reopen_races_no_reader(void)
{
    int ret = 0;

    for (unsigned int i = 0; i < REOPENS && ret == 0; i++) {
        ret = copy_beside_a_reader();
    }

    return ret;
}

/*!
 * @brief Set up a volume's open-fork list over a server whose rings serve a
 *        mount
 *
 * @param[out] volume       the volume, zeroed first
 * @param[in]  writebehind  the mount's writebehind
 * @returns 0, or -1 without memory
 */
static int bare_volume(struct afp_volume *volume, unsigned int writebehind)
{
    memset(volume, 0, sizeof(*volume));
    volume->server = afp_server_init(NULL);

    if (!volume->server) {
        return -1;
    }

    rings_set_counts(volume->server, 16, writebehind);
    pthread_mutex_init(&volume->open_forks_mutex, NULL);
    return 0;
}

/*!
 * @brief Free what bare_volume() set up
 *
 * Called once the case's steps have passed: a failed step can leave a ring
 * its free cannot walk.
 *
 * @param[in,out] volume  the volume
 */
static void bare_volume_free(struct afp_volume *volume)
{
    pthread_mutex_destroy(&volume->open_forks_mutex);
    afp_server_release(volume->server);
}

/*!
 * @brief A fork's record of a file
 *
 * @param[in] did   the file's directory
 * @param[in] name  its name, its wire form too
 * @param[in] cnid  its node ID, or 0
 * @returns the record, or NULL without memory
 */
static struct afp_file_info *named_fork(unsigned int did, const char *name,
                                        unsigned int cnid)
{
    struct afp_file_info *fp = fork_record_new();

    if (fp) {
        fp->did = did;
        fp->cnid = cnid;
        snprintf(fp->name, sizeof(fp->name), "%s", name);
        snprintf(fp->basename, sizeof(fp->basename), "%s", name);
    }

    return fp;
}

/*!
 * @brief Give a fork's entry back where it holds one, and drop its record
 *
 * @param[in,out] server  the fork's server
 * @param[in,out] fp      the fork, or NULL
 */
static void put_fork(struct afp_server *server, struct afp_file_info *fp)
{
    if (fp && fp->behind) {
        rings_behind_give(server, fp);
    }

    fork_record_put(fp);
}

/*!
 * @brief A write-behind entry's make that fails gives the fork no entry and
 *        leaves the ring as it was, and the fork's next take makes it afresh
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_make_gives_the_fork_no_entry(void)
{
    struct afp_volume volume;
    const struct afp_behind_ring *ring;
    struct afp_file_info *fp;
    const struct afp_behind *failed;
    const struct afp_behind *e;
    int ret = 0;

    if (bare_volume(&volume, 4) != 0) {
        return 1;
    }

    ring = &volume.server->behind_ring;
    fp = named_fork(2, "f", 7);
    fail_makes(ring);
    failed = fp ? fork_behind_take(&volume, fp) : NULL;
    fail_makes(NULL);

    if (!fp) {
        ret = 2;
    } else if (failed || fp->behind) {
        ret = 3;
    } else if (ring->made != 0 || rings_behind_taken(volume.server) != 0) {
        ret = 4;
    } else {
        e = fork_behind_take(&volume, fp);

        if (!e || e->number != 0 || e->fork != fp || fp->behind != e
                || e->post.number != AFP_POST_BEHIND) {
            ret = 5;
        } else if (ring->made != 1 || rings_behind_taken(volume.server) != 1) {
            ret = 6;
        } else if (ring->keys[0] != 7 || ring->names[0].did != 2
                   || ring->names[0].hash != rings_name_hash("f")) {
            ret = 7;
        } else {
            rings_behind_give(volume.server, fp);

            if (fp->behind || e->fork || ring->keys[0] != 0
                    || rings_behind_taken(volume.server) != 0) {
                ret = 8;
            }
        }
    }

    if (ret == 0) {
        put_fork(volume.server, fp);
        bare_volume_free(&volume);
    }

    return ret;
}

/*!
 * @brief An entry given back is the next fork's, the lowest free number, with
 *        no entry made for it; a fork with no node ID is keyed 1
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_entry_given_back_is_taken_again(void)
{
    struct afp_volume volume;
    const struct afp_behind_ring *ring;
    struct afp_file_info *forks[3];
    const struct afp_behind *first;
    int ret = 0;

    if (bare_volume(&volume, 4) != 0) {
        return 1;
    }

    ring = &volume.server->behind_ring;
    forks[0] = named_fork(2, "a", 7);
    forks[1] = named_fork(2, "b", 0);
    forks[2] = named_fork(2, "c", 9);

    if (!forks[0] || !forks[1] || !forks[2]) {
        ret = 2;
    } else {
        first = fork_behind_take(&volume, forks[0]);

        if (!first || !fork_behind_take(&volume, forks[1])
                || forks[1]->behind->number != 1 || ring->keys[1] != 1) {
            ret = 3;
        } else {
            rings_behind_give(volume.server, forks[0]);

            if (fork_behind_take(&volume, forks[2]) != first
                    || ring->made != 2 || ring->keys[0] != 9) {
                ret = 4;
            }
        }
    }

    if (ret == 0) {
        for (unsigned int i = 0; i < 3; i++) {
            put_fork(volume.server, forks[i]);
        }

        bare_volume_free(&volume);
    }

    return ret;
}

/*!
 * @brief With every entry of the write-behind ring taken, the next fork's
 *        take gives none
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_full_ring_gives_the_fork_no_entry(void)
{
    struct afp_volume volume;
    struct afp_file_info *forks[AFP_RING_ENTRIES + 1];
    unsigned int taken = 0;
    int ret = 0;

    if (bare_volume(&volume, 1) != 0) {
        return 1;
    }

    memset(forks, 0, sizeof(forks));

    for (unsigned int i = 0; i <= AFP_RING_ENTRIES; i++) {
        forks[i] = named_fork(2, "f", i + 2);

        if (!forks[i]) {
            ret = 2;
        }
    }

    while (ret == 0 && taken < AFP_RING_ENTRIES
            && fork_behind_take(&volume, forks[taken])) {
        taken++;
    }

    if (ret == 0 && taken != AFP_RING_ENTRIES) {
        ret = 3;
    } else if (ret == 0 && (fork_behind_take(&volume, forks[taken])
                            || forks[taken]->behind)) {
        ret = 4;
    } else if (ret == 0 && rings_behind_taken(volume.server)
               != AFP_RING_ENTRIES) {
        ret = 5;
    }

    if (ret == 0) {
        for (unsigned int i = 0; i <= AFP_RING_ENTRIES; i++) {
            put_fork(volume.server, forks[i]);
        }

        bare_volume_free(&volume);
    }

    return ret;
}

/*!
 * @brief A rename and an exchange rewrite a listed fork's entry from its
 *        record: the new directory and name, and the node ID it is left
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_rename_and_an_exchange_rewrite_the_entry(void)
{
    const struct ml_target a = { 2, "a", "a" };
    const struct ml_target c = { 3, "c", "c" };
    const struct ml_target d = { 3, "d", "d" };
    const struct ml_target g = { 3, "g", "g" };
    struct afp_volume volume;
    const struct afp_behind_ring *ring;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    int ret = 0;

    if (bare_volume(&volume, 4) != 0) {
        return 1;
    }

    ring = &volume.server->behind_ring;
    fp = named_fork(a.did, a.name, 7);
    other = named_fork(g.did, g.name, 11);

    if (!fp || !other) {
        ret = 2;
    } else {
        fp->largelist_next = other;
        volume.open_forks = fp;

        if (!fork_behind_take(&volume, fp)
                || !fork_behind_take(&volume, other)) {
            ret = 3;
        }
    }

    if (ret == 0) {
        rename_opened_forks(&volume, &a, &c, 0);

        if (ring->keys[0] != 7 || ring->names[0].did != c.did
                || ring->names[0].hash != rings_name_hash(c.name)) {
            ret = 4;
        }
    }

    if (ret == 0) {
        exchange_opened_forks(&volume, &c, &d, 1, 0, 0);

        if (ring->keys[0] != 1 || ring->names[0].did != d.did
                || ring->names[0].hash != rings_name_hash(d.name)) {
            ret = 5;
        }
    }

    if (ret == 0) {
        /* An exchange left unanswered swaps no names, and takes node IDs. */
        exchange_opened_forks(&volume, &g, &c, 0, 0, 0);

        if (ring->keys[1] != 1
                || ring->names[1].hash != rings_name_hash(g.name)) {
            ret = 6;
        }
    }

    if (ret == 0) {
        volume.open_forks = NULL;
        put_fork(volume.server, fp);
        put_fork(volume.server, other);
        bare_volume_free(&volume);
    }

    return ret;
}

/*!
 * @brief The posts a server's port has linked
 *
 * @param[in] server  the server
 * @returns the count
 */
static uint64_t port_posts(struct afp_server *server)
{
    uint64_t posts;
    pthread_mutex_lock(&server->ring.lock);
    posts = server->port.posts;
    pthread_mutex_unlock(&server->ring.lock);
    return posts;
}

/*!
 * @brief End the session's connection from the server, and wait for the end
 *        of the live connection to be stored
 *
 * @param[in,out] fake  the fake server
 * @returns 0, or -1 at the dead wait
 */
static int drop_live_session(struct afp_fake_server *fake)
{
    unsigned int stored;
    pthread_mutex_lock(&points_lock);
    stored = end_stores;
    pthread_mutex_unlock(&points_lock);
    afp_fake_server_drop(fake);
    return await_point_count(&end_stores, stored + 1);
}

/*!
 * @brief A drop and a reconnect that connects queue the server's post only
 *        where a write-behind entry is taken
 *
 * @param[in] taken  1 for an entry the open fork takes first
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reconnect_posts_only_beside_an_entry(int taken)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    uint64_t posts;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;

    if (afp_fake_server_listen(&fake) != 0) {
        return 1;
    }

    server = afp_fake_server_mount(&fake, 16, 4, 1, "/file", &volume, &fp);

    if (!server) {
        afp_fake_server_stop_listening(&fake);
        return 2;
    }

    reset_points();
    /* The act on the post would give the idle entry back; the removal's stop
     * lets it go. */
    hold_acts(1);

    if (taken && !fork_behind_take(volume, fp)) {
        ret = 3;
    } else {
        posts = port_posts(server);

        if (drop_live_session(&fake) != 0) {
            ret = 4;
        } else if (afp_server_reconnect(server, mesg, &len, sizeof(mesg))
                   != 0) {
            ret = 5;
        } else if (port_posts(server) != posts + (uint64_t) taken) {
            ret = 6;
        }
    }

    if (fp->behind) {
        rings_behind_give(server, fp);
    }

    ml_close(volume, fp);
    fork_record_put(fp);
    afp_logout(server);
    afp_server_remove(server);
    afp_fake_server_stop_listening(&fake);
    return ret;
}

/*!
 * @brief A mount's deferred sender is made with its counts and waits at its
 *        port, and the fake server's stop stops it once, on its own thread
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_made_sender_keeps_the_counts(void)
{
    struct afp_fake_server fake;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    reset_points();

    if (ml_start_deferred_sender(&fake.volume, 16, 4, 2) != 0
            || points_count(&sender_makes) != 1) {
        ret = 2;
    } else if (fake.volume.readahead != 16 || fake.volume.writebehind != 4
               || fake.volume.prefetch != 2
               || fake.server->spares.readahead != 16
               || fake.server->spares.writebehind != 4) {
        ret = 3;
    } else if (await_point_count(&port_waits, 1) != 0) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && !stopped_once_by(pthread_self())) {
        ret = 5;
    }

    return ret;
}

/* A server's removal on a thread of its own, and its return */
struct removal {
    struct afp_server *server;
    unsigned int returned;  /*!< under points_lock */
};

/*!
 * @brief Remove a server, then say so
 *
 * @param[in,out] arg  the removal
 * @returns NULL
 */
static void *remove_the_server(void *arg)
{
    struct removal *r = arg;
    afp_server_remove(r->server);
    pthread_mutex_lock(&points_lock);
    r->returned = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief A server's removal stops its deferred sender on the remover's
 *        thread, the sender waiting at its port or held before an act
 *
 * @param[in] held  1 for the sender held before its act on a post
 * @returns 0, or the number of the step that failed
 */
static int utest_a_removal_stops_the_sender(int held)
{
    struct afp_fake_server fake;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    /* A remover that never returns keeps its record */
    struct removal *r = calloc(1, sizeof(*r));
    struct dsi_post *post;
    pthread_t remover;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;

    if (!r || afp_fake_server_listen(&fake) != 0) {
        free(r);
        return 1;
    }

    reset_points();
    r->server = afp_fake_server_mount(&fake, 16, 4, 1, "/file", &volume, &fp);

    if (!r->server) {
        afp_fake_server_stop_listening(&fake);
        free(r);
        return 2;
    }

    ml_close(volume, fp);
    fork_record_put(fp);

    if (await_point_count(&port_waits, 1) != 0) {
        ret = 3;
    } else if (held) {
        hold_acts(1);
        post = &r->server->post;
        afpc_dsi_post_queue(r->server, &post, 1);

        if (await_point_count(&acts, 1) != 0) {
            ret = 4;
        }
    }

    afp_logout(r->server);

    if (ret != 0) {
        give_up_points();
        afp_server_remove(r->server);
    } else if (pthread_create(&remover, NULL, remove_the_server, r) != 0) {
        ret = 5;
        afp_server_remove(r->server);
    } else if (await_point_count(&r->returned, 1) != 0) {
        r = NULL;
        ret = 6;
    } else {
        pthread_join(remover, NULL);

        if (!stopped_once_by(remover)
                || points_count(&acts) != (unsigned int) held) {
            ret = 7;
        }
    }

    free(r);
    afp_fake_server_stop_listening(&fake);
    return ret;
}

/*!
 * @brief A completion, or a post with no call, while the deferred sender acts
 *        on a write-behind entry queues its post again, taken after the act
 *
 * @param[in] completion  1 for the reply of a call the post is armed on, 0
 *                        for a post with no call
 * @returns 0, or the number of the step that failed
 */
static int utest_a_post_queued_during_its_act_is_taken_again(int completion)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_behind *e = NULL;
    struct dsi_post *post;
    struct afp_call call;
    struct afp_dirent entry;
    unsigned int waits = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.hold = afpGetFileDirParms;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    reset_points();
    fp = named_fork(2, "f", 7);

    if (!fp || ml_start_deferred_sender(&fake.volume, 16, 4, 1) != 0
            || !(e = fork_behind_take(&fake.volume, fp))) {
        ret = 2;
    } else if (await_point_count(&port_waits, 1) != 0) {
        ret = 3;
    } else {
        hold_acts(1);
        post = &e->post;
        afpc_dsi_post_queue(fake.server, &post, 1);

        if (await_point_count(&acts, 1) != 0) {
            ret = 4;
        } else if (!completion) {
            afpc_dsi_post_queue(fake.server, &post, 1);
        } else if (afp_getfiledirparms_ask(&fake.volume, AFP_ROOT_DID,
                                           kFPNodeIDBit, kFPNodeIDBit, "file",
                                           &call, &entry) != 0) {
            ret = 5;
        } else if (afp_fake_server_wait_held(&fake) != 0) {
            ret = 6;
        } else {
            afp_post_arm(&e->post, &call);
            afp_fake_server_release(&fake);

            if (afp_call_wait(&call) != 0) {
                ret = 7;
            }
        }

        if (ret == 0 && port_posts(fake.server) != 2) {
            ret = 8;
        }

        waits = points_count(&port_waits);
        hold_acts(0);

        if (ret == 0 && await_point_count(&port_waits, waits + 1) != 0) {
            ret = 9;
        } else if (ret == 0 && (points_count(&acts) != 2
                                || noted_take_pops() != 2)) {
            ret = 10;
        }
    }

    if (ret == 0) {
        put_fork(fake.server, fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A mount whose deferred sender cannot be made has its counts off and
 *        says so in its log
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_sender_make_turns_the_counts_off(void)
{
    struct afp_fake_server fake;
    int rc;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    snprintf(fake.volume.volume_name_printable,
             sizeof(fake.volume.volume_name_printable), "vol");
    reset_points();
    fail_sender_makes(EAGAIN);
    rc = ml_start_deferred_sender(&fake.volume, 16, 4, 1);
    fail_sender_makes(0);

    if (rc != -EAGAIN || points_count(&sender_makes) != 1) {
        ret = 2;
    } else if (fake.volume.readahead || fake.volume.writebehind
               || fake.volume.prefetch || fake.server->spares.readahead
               || fake.server->spares.writebehind) {
        ret = 3;
    } else if (!warned("Volume vol: readahead and writebehind off")) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && points_count(&stops) != 0) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief A mount that can neither read ahead nor write behind makes no
 *        deferred sender, and its counts are 0
 *
 * @param[in] afp2  1 for counts on an AFP 2 server, 0 for both counts 0
 * @returns 0, or the number of the step that failed
 */
static int utest_a_mount_with_nothing_to_defer_makes_no_sender(int afp2)
{
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_fake_server fake;
    unsigned int scale = afp2 ? 1 : 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    if (afp2) {
        fake.server->using_version = &afp22;
    }

    reset_points();

    if (ml_start_deferred_sender(&fake.volume, 16 * scale, 4 * scale, 1)
            != 0) {
        ret = 2;
    } else if (points_count(&sender_makes) != 0) {
        ret = 3;
    } else if (fake.volume.readahead || fake.volume.writebehind
               || fake.volume.prefetch || fake.server->spares.readahead
               || fake.server->spares.writebehind) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && points_count(&stops) != 0) {
        ret = 5;
    }

    return ret;
}

/* A write case's quantum: the fake server reads no request past 64 KiB */
#define WRITE_QUANTUM (32U * 1024U)
/* A short write's bytes */
#define SHORT_WRITE 4096U
/* A write far from the others, so it continues no held run */
#define ELSEWHERE (256U * 1024U)

/* The fake server's file, into which FPWriteExt writes */
static unsigned char file_bytes[512U * 1024U];

/*!
 * @brief A case's byte at an offset of the file
 *
 * @param[in] at    the offset
 * @param[in] seed  the case's pattern
 * @returns the byte
 */
static unsigned char byte_at(uint64_t at, unsigned int seed)
{
    return (unsigned char)(at * 31U + seed + (at >> 9));
}

/*!
 * @brief Fill a buffer with a case's bytes of the file from an offset
 *
 * @param[out] buf   the buffer
 * @param[in]  len   its bytes
 * @param[in]  at    the offset
 * @param[in]  seed  the case's pattern
 */
static void fill(char *buf, size_t len, uint64_t at, unsigned int seed)
{
    for (size_t i = 0; i < len; i++) {
        buf[i] = (char) byte_at(at + i, seed);
    }
}

/*!
 * @brief Whether the fake server's file holds a case's bytes over a range
 *
 * @param[in] at    the range's first byte
 * @param[in] len   its bytes
 * @param[in] seed  the case's pattern
 * @returns 1 where every byte is the case's
 */
static int landed(uint64_t at, size_t len, unsigned int seed)
{
    for (size_t i = 0; i < len; i++) {
        if (file_bytes[at + i] != byte_at(at + i, seed)) {
            return 0;
        }
    }

    return 1;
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

    for (unsigned int i = 0; fake->ncommands < sizeof(fake->commands)
            && i < fake->ncommands && place == UINT_MAX; i++) {
        if (fake->commands[i] == command && nth-- == 0) {
            place = i;
        }
    }

    pthread_mutex_unlock(&fake->lock);
    return place;
}

/*!
 * @brief The offset and length of the nth FPWriteExt the fake server recorded
 *
 * @param[in]  fake  the fake server
 * @param[in]  nth   its count from 0
 * @param[out] len   receives its length, or NULL
 * @returns the offset, or UINT64_MAX where the record holds fewer
 */
static uint64_t written_at(struct afp_fake_server *fake, unsigned int nth,
                           uint64_t *len)
{
    unsigned int place = recorded(fake, afpWriteExt, nth);
    uint64_t at = UINT64_MAX;

    if (place != UINT_MAX) {
        pthread_mutex_lock(&fake->lock);
        memcpy(&at, fake->requests[place] + 4, sizeof(at));
        at = ntoh64(at);

        if (len) {
            memcpy(len, fake->requests[place] + 12, sizeof(*len));
            *len = ntoh64(*len);
        }

        pthread_mutex_unlock(&fake->lock);
    }

    return at;
}

/*!
 * @brief Settle a session: rounds of a barrier, whose reply follows every
 *        earlier one, then the deferred sender idle, for the acts' own sends
 *
 * @param[in,out] server  the session's server
 * @returns 0, or -1 at the dead wait or where a barrier fails
 */
static int settle(struct afp_server *server)
{
    for (int i = 0; i < 3; i++) {
        if (afp_getsrvrmsg(server, AFPMESG_LOGIN, 1, NULL) != 0
                || await_port(server) != 0) {
            return -1;
        }
    }

    return 0;
}

/*!
 * @brief Open a socketpair session on a fake Netatalk server whose mount
 *        writes behind, and its file for writing
 *
 * The caller zeroes the fake and sets its other fields, then the points,
 * first.
 *
 * @param[in,out] fake         the fake server
 * @param[in]     writebehind  the mount's writebehind
 * @param[out]    fp           receives the open file
 * @returns 0, or -1 where a step fails
 */
static int start_writing(struct afp_fake_server *fake,
                         unsigned int writebehind, struct afp_file_info **fp)
{
    memset(file_bytes, 0, sizeof(file_bytes));
    fake->written = file_bytes;
    fake->written_room = sizeof(file_bytes);
    *fp = NULL;

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    fake->server->quantum = WRITE_QUANTUM;
    fake->server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake->volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING
                                | VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    fake->volume.mapping = AFP_MAPPING_COMMON;

    if (ml_start_deferred_sender(&fake->volume, 0, writebehind, 1) != 0
            || ml_open(&fake->volume, "/file", O_RDWR, fp) != 0) {
        *fp = NULL;
        afp_fake_server_stop(fake);
        return -1;
    }

    return 0;
}

/*!
 * @brief Close a write case's file, where it opened, and stop its session
 *
 * @param[in,out] fake  the fake server
 * @param[in,out] fp    the file, or NULL
 */
static void stop_writing(struct afp_fake_server *fake,
                         struct afp_file_info *fp)
{
    if (fp) {
        ml_close(&fake->volume, fp);
        fork_record_put(fp);
    }

    afp_fake_server_stop(fake);
}

/*!
 * @brief Close and release a case's other forks, NULL ones passed over
 *
 * @param[in,out] volume  their volume
 * @param[in,out] a       a fork, or NULL
 * @param[in,out] b       a fork, or NULL
 * @param[in,out] c       a fork, or NULL
 */
static void close_forks(struct afp_volume *volume, struct afp_file_info *a,
                        struct afp_file_info *b, struct afp_file_info *c)
{
    struct afp_file_info *forks[] = { a, b, c };

    for (unsigned int i = 0; i < 3; i++) {
        if (forks[i]) {
            ml_close(volume, forks[i]);
            fork_record_put(forks[i]);
        }
    }
}

/*!
 * @brief Hold the fake server's next request of a command again
 *
 * @param[in,out] fake     the fake server
 * @param[in]     command  the command
 */
static void hold_again(struct afp_fake_server *fake, uint8_t command)
{
    pthread_mutex_lock(&fake->hold_mutex);
    fake->hold = command;
    fake->held = 0;
    fake->released = 0;
    pthread_mutex_unlock(&fake->hold_mutex);
}

/* What a case's call on a thread of its own does */
enum case_op {
    CASE_WRITE,
    CASE_FSYNC,
    CASE_STAT,
    CASE_RENAME,
    CASE_READ,
    CASE_LIST,
    CASE_CLOSE,
    CASE_SUSPEND,
    CASE_EXIT,
    CASE_DETACH,
    CASE_FLUSH,
    CASE_RECONNECT,
    CASE_NOTICE,
    CASE_EXCHANGE,
};

/* A case's call on a thread of its own, and its answer */
struct case_call {
    enum case_op op;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    const char *data;
    char *buf;              /*!< a read's bytes */
    struct afp_listing *listing;
    size_t size;
    off_t offset;
    int append;
    const char *path;
    const char *to;         /*!< a rename's new path, an exchange's other */
    struct stat st;
    int result;
    unsigned int done;      /*!< under points_lock */
    pthread_t thread;
};

/*!
 * @brief Make a case's call, then say so
 *
 * @param[in,out] arg  the call
 * @returns NULL
 */
static void *call_apart(void *arg)
{
    struct case_call *c = arg;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    int result;
    int eof = 0;

    switch (c->op) {
    case CASE_WRITE:
        result = ml_write(c->volume, c->data, c->size, c->offset, c->append,
                          c->fp);
        break;

    case CASE_READ:
        result = ml_read(c->volume, c->buf, c->size, c->offset, c->fp, &eof);
        break;

    case CASE_LIST:
        result = ml_readdir(c->volume, c->path, c->listing);
        break;

    case CASE_CLOSE:
        result = ml_close(c->volume, c->fp);
        break;

    case CASE_FSYNC:
        result = ml_fsync(c->volume, c->fp);
        break;

    case CASE_RENAME:
        result = ml_rename(c->volume, c->path, c->to);
        break;

    case CASE_SUSPEND:
        result = afp_server_suspend(c->volume->server);
        break;

    case CASE_EXIT:
        result = afp_server_exit_drain(c->volume->server);
        break;

    case CASE_DETACH:
        result = afp_detach_volume(c->volume);
        break;

    case CASE_FLUSH:
        result = ml_flush(c->fp);
        break;

    case CASE_RECONNECT:
        result = afp_server_reconnect(c->volume->server, mesg, &len,
                                      sizeof(mesg));
        break;

    case CASE_NOTICE:
        afp_server_shutdown_notice(c->volume->server);
        result = 0;
        break;

    case CASE_EXCHANGE:
        result = ml_exchange(c->volume, c->path, c->to);
        break;

    default:
        result = ml_getattr(c->volume, c->path, &c->st);
        break;
    }

    pthread_mutex_lock(&points_lock);
    c->result = result;
    c->done = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief Start a case's write on a thread of its own
 *
 * @param[out]    c       the call
 * @param[in,out] volume  the file's volume
 * @param[in,out] fp      the file
 * @param[in]     data    the bytes
 * @param[in]     size    their count
 * @param[in]     offset  where they go
 * @param[in]     append  1 for an append
 * @returns 0, or -1 where the thread cannot start
 */
static int start_write(struct case_call *c, struct afp_volume *volume,
                       struct afp_file_info *fp, const char *data,
                       size_t size, off_t offset, int append)
{
    memset(c, 0, sizeof(*c));
    c->op = CASE_WRITE;
    c->volume = volume;
    c->fp = fp;
    c->data = data;
    c->size = size;
    c->offset = offset;
    c->append = append;
    return pthread_create(&c->thread, NULL, call_apart, c) == 0 ? 0 : -1;
}

/*!
 * @brief Start a case's read on a thread of its own
 *
 * @param[out]    c       the call
 * @param[in,out] volume  the file's volume
 * @param[in,out] fp      the file
 * @param[out]    buf     receives the bytes
 * @param[in]     size    their count
 * @param[in]     offset  where they come from
 * @returns 0, or -1 where the thread cannot start
 */
static int start_read(struct case_call *c, struct afp_volume *volume,
                      struct afp_file_info *fp, char *buf, size_t size,
                      off_t offset)
{
    memset(c, 0, sizeof(*c));
    c->op = CASE_READ;
    c->volume = volume;
    c->fp = fp;
    c->buf = buf;
    c->size = size;
    c->offset = offset;
    return pthread_create(&c->thread, NULL, call_apart, c) == 0 ? 0 : -1;
}

/*!
 * @brief Wait until a point's arrivals pass a count read before
 *
 * @param[in] point   the point
 * @param[in] before  its arrivals before
 * @returns 0 once one more has arrived, -1 at the dead wait
 */
static int await_arrival(enum afpc_point point, unsigned int before)
{
    return await_point_count(&counts[point], before + 1);
}

/*!
 * @brief Start a case's call other than a write on a thread of its own
 *
 * @param[out]    c       the call
 * @param[in]     op      CASE_FSYNC, CASE_STAT, CASE_RENAME, CASE_EXCHANGE, or
 *                        one of the volume's server or the volume
 * @param[in,out] volume  the volume
 * @param[in,out] fp      the file, for an fsync
 * @param[in]     path    the path, for a stat, a rename or an exchange
 * @param[in]     to      a rename's new path or an exchange's other file, or
 *                        NULL
 * @returns 0, or -1 where the thread cannot start
 */
static int start_call(struct case_call *c, enum case_op op,
                      struct afp_volume *volume, struct afp_file_info *fp,
                      const char *path, const char *to)
{
    memset(c, 0, sizeof(*c));
    c->op = op;
    c->volume = volume;
    c->fp = fp;
    c->path = path;
    c->to = to;
    return pthread_create(&c->thread, NULL, call_apart, c) == 0 ? 0 : -1;
}

/*!
 * @brief Start a case's listing of a folder on a thread of its own
 *
 * @param[out]    c       the call
 * @param[in,out] volume  the volume
 * @param[in]     path    the folder
 * @param[out]    l       receives the listing, zeroed by the caller
 * @returns 0, or -1 where the thread cannot start
 */
static int start_listing(struct case_call *c, struct afp_volume *volume,
                         const char *path, struct afp_listing *l)
{
    memset(c, 0, sizeof(*c));
    c->op = CASE_LIST;
    c->volume = volume;
    c->path = path;
    c->listing = l;
    return pthread_create(&c->thread, NULL, call_apart, c) == 0 ? 0 : -1;
}

/*!
 * @brief Wait until a case's call has returned or a point's arrivals pass a
 *        count read before, under the dead wait
 *
 * @param[in] c       the call
 * @param[in] point   the point
 * @param[in] before  its arrivals before
 * @returns 0 once either has, -1 at the dead wait
 */
static int await_call_or_arrival(const struct case_call *c,
                                 enum afpc_point point, unsigned int before)
{
    struct timespec dead;
    int waited = 0;
    int ret;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!c->done && counts[point] <= before && !points_given_up
            && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    ret = c->done || counts[point] > before ? 0 : -1;
    pthread_mutex_unlock(&points_lock);
    return ret;
}

/*!
 * @brief Wait for a case's call to return, under the dead wait
 *
 * @param[in,out] c  the call
 * @returns 0 once it has returned and its thread joined, else -1
 */
static int end_call(struct case_call *c)
{
    if (await_point_count(&c->done, 1) != 0) {
        return -1;
    }

    pthread_join(c->thread, NULL);
    return 0;
}

/*!
 * @brief A suspend whose FPZzzzz the server refuses, with nothing written,
 *        queues no post at its clear, the session left awake and unmarked
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_suspend_queues_no_post(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    uint64_t posts;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpZzzzz;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    posts = port_posts(fake.server);

    if (afp_server_suspend(fake.server) != -1) {
        ret = 2;
    } else if (port_posts(fake.server) != posts) {
        ret = 3;
    } else if (afpc_dsi_is_ending(fake.server)
               || afp_server_is_suspended(fake.server)) {
        ret = 4;
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A write behind returns while the fake server holds its reply, its
 *        bytes land and its entry goes back at the reply, with no further call
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_returns_before_its_reply(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 1);

    if (start_write(&w, &fake.volume, fp, data, sizeof(data), 0, 0) != 0) {
        ret = 2;
    } else if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else if (end_call(&w) != 0 || w.result != (int) sizeof(data)) {
        /* Under its reply's hold, the write returned. */
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 5;
    } else if (ret == 0 && (rings_behind_taken(fake.server) != 0
                            || fp->behind)) {
        ret = 6;
    } else if (ret == 0 && (!landed(0, sizeof(data), 1)
                            || afp_fake_server_count(&fake, afpWriteExt)
                            != 1)) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief Short writes while a write of the fork is on its way are held and
 *        joined, and leave as one request at its reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_small_writes_join_into_a_quantum(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[4 * SHORT_WRITE];
    uint64_t len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 2);

    for (unsigned int i = 0; i < 4 && ret == 0; i++) {
        if (ml_write(&fake.volume, data + i * SHORT_WRITE, SHORT_WRITE,
                     i * SHORT_WRITE, 0, fp) != (int) SHORT_WRITE) {
            ret = 2;
        }
    }

    if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 4;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                            || written_at(&fake, 1, &len) != SHORT_WRITE
                            || len != 3 * SHORT_WRITE)) {
        ret = 5;
    } else if (ret == 0 && (!landed(0, sizeof(data), 2) || fp->behind)) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A write that finds bytes held and no write out sends the run in its
 *        own call, joined, and queues no post for it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_writer_sends_the_held_run_in_its_own_call(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[2 * SHORT_WRITE];
    uint64_t posts;
    uint64_t len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 3);
    refuse_sends(fp);

    /* Refused at once, the bytes stay held with nothing out. */
    if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, fp)
            != (int) SHORT_WRITE || !fp->behind || fp->behind->len == 0) {
        ret = 2;
    }

    refuse_sends(NULL);
    hold_again(&fake, afpWriteExt);
    posts = port_posts(fake.server);

    if (ret == 0 && ml_write(&fake.volume, data + SHORT_WRITE, SHORT_WRITE,
                             SHORT_WRITE, 0, fp) != (int) SHORT_WRITE) {
        ret = 3;
    } else if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    } else if (ret == 0 && port_posts(fake.server) != posts) {
        ret = 5;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 6;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 1
                            || written_at(&fake, 0, &len) != 0
                            || len != sizeof(data)
                            || !landed(0, sizeof(data), 3))) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A write that does not continue the held run sends the run first
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_elsewhere_sends_the_held_run_first(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char first[SHORT_WRITE];
    char held[SHORT_WRITE];
    char elsewhere[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(first, sizeof(first), 0, 4);
    fill(held, sizeof(held), SHORT_WRITE, 4);
    fill(elsewhere, sizeof(elsewhere), ELSEWHERE, 4);

    if (ml_write(&fake.volume, first, sizeof(first), 0, 0, fp)
            != (int) sizeof(first)
            || ml_write(&fake.volume, held, sizeof(held), SHORT_WRITE, 0, fp)
            != (int) sizeof(held)
            || ml_write(&fake.volume, elsewhere, sizeof(elsewhere), ELSEWHERE,
                        0, fp) != (int) sizeof(elsewhere)) {
        ret = 2;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 3;
    } else if (ret == 0 && (written_at(&fake, 0, NULL) != 0
                            || written_at(&fake, 1, NULL) != SHORT_WRITE
                            || written_at(&fake, 2, NULL) != ELSEWHERE)) {
        ret = 4;
    } else if (ret == 0 && (!landed(0, 2 * SHORT_WRITE, 4)
                            || !landed(ELSEWHERE, SHORT_WRITE, 4))) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A write elsewhere while the held run cannot leave answers EIO and
 *        sends none of its bytes, and the held bytes reach the server first
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_elsewhere_sends_held_bytes_first(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char held[SHORT_WRITE];
    char elsewhere[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(held, sizeof(held), 0, 5);
    fill(elsewhere, sizeof(elsewhere), ELSEWHERE, 5);
    refuse_sends(fp);

    if (ml_write(&fake.volume, held, sizeof(held), 0, 0, fp)
            != (int) sizeof(held)) {
        ret = 2;
    } else if (ml_write(&fake.volume, elsewhere, sizeof(elsewhere), ELSEWHERE,
                        0, fp) != -EIO) {
        ret = 3;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_write(&fake.volume, elsewhere, sizeof(elsewhere),
                             ELSEWHERE, 0, fp) != (int) sizeof(elsewhere)) {
        ret = 4;
    } else if (ret == 0 && settle(fake.server) != 0) {
        ret = 5;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                            || written_at(&fake, 0, NULL) != 0
                            || written_at(&fake, 1, NULL) != ELSEWHERE)) {
        ret = 6;
    } else if (ret == 0 && (!landed(0, sizeof(held), 5)
                            || !landed(ELSEWHERE, sizeof(elsewhere), 5))) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A write filling a held run that cannot leave takes its bytes back
 *        and answers EIO with more to place, else returns its count
 *
 * @param[in] exact  1 for a write whose last byte fills the run
 * @returns 0, or the number of the step that failed
 */
static int utest_a_full_run_that_cannot_leave(int exact)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct stat st;
    char data[WRITE_QUANTUM + 2 * SHORT_WRITE];
    const size_t fills = WRITE_QUANTUM - 2 * SHORT_WRITE;
    const size_t last = exact ? fills : fills + SHORT_WRITE;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 6);

    /* A write on its way, then a held run of two short writes. */
    if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, fp)
            != (int) SHORT_WRITE
            || ml_write(&fake.volume, data + SHORT_WRITE, 2 * SHORT_WRITE,
                        SHORT_WRITE, 0, fp) != (int)(2 * SHORT_WRITE)) {
        ret = 2;
    }

    refuse_sends(fp);

    if (ret == 0 && ml_write(&fake.volume, data + 3 * SHORT_WRITE, last,
                             3 * SHORT_WRITE, 0, fp)
            != (exact ? (int) last : -EIO)) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    /* The stat's drain is refused, so the length is the held run's end. */
    if (ret == 0 && ml_getattr(&fake.volume, "/file", &st) != 0) {
        ret = 4;
    } else if (ret == 0 && (uint64_t) st.st_size
               != (exact ? 3 * SHORT_WRITE + last : 3 * SHORT_WRITE)) {
        ret = 5;
    }

    refuse_sends(NULL);

    if (ret == 0 && (ml_flush(fp) != 0
                     || settle(fake.server) != 0)) {
        ret = 6;
    } else if (ret == 0 && !landed(0, exact ? 3 * SHORT_WRITE + last
                                   : 3 * SHORT_WRITE, 6)) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A refused write behind's answer fails its fork: the next write
 *        answers ENOSPC and sends nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_quantum_fails_the_next_write(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 7);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 2;
    } else if (settle(fake.server) != 0) {
        ret = 3;
    } else if (ml_write(&fake.volume, data, sizeof(data), SHORT_WRITE, 0, fp)
               != -ENOSPC) {
        ret = 4;
    } else if (afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A reply that comes while a writer holds its fork's turn queues no
 *        post, and the writer takes that answer itself
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reply_under_the_turn_queues_no_post(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    static char data[WRITE_QUANTUM];
    uint64_t posts;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 8);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 2;
    } else {
        unsigned int held = points_count(&counts[AFPC_POINT_BEHIND_HELD]);
        /* The same bytes again: the second write waits for the first. */
        hold_at(AFPC_POINT_BEHIND_HELD, fp);

        if (start_write(&w, &fake.volume, fp, data, sizeof(data), 0, 0)
                != 0) {
            ret = 3;
        } else if (await_arrival(AFPC_POINT_BEHIND_HELD, held) != 0) {
            ret = 4;
        } else {
            posts = port_posts(fake.server);
            afp_fake_server_release(&fake);

            if (afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0
                    || port_posts(fake.server) != posts) {
                ret = 5;
            }

            let_go();

            if (end_call(&w) != 0 || w.result != (int) sizeof(data)) {
                ret = ret ? ret : 6;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 7;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                            || fp->behind)) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A whole piece over bytes on their way waits for their answer before
 *        it is sent
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_over_bytes_on_their_way_waits(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    static char data[2 * WRITE_QUANTUM];
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 9);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ml_write(&fake.volume, data, WRITE_QUANTUM, 0, 0, fp)
            != (int) WRITE_QUANTUM) {
        ret = 2;
    } else if (start_write(&w, &fake.volume, fp, data + WRITE_QUANTUM / 2,
                           WRITE_QUANTUM, WRITE_QUANTUM / 2, 0) != 0) {
        ret = 3;
    } else {
        /* It waits for the reply the fake server holds. */
        if (await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
            ret = 4;
        }

        afp_fake_server_release(&fake);

        if (end_call(&w) != 0 || w.result != (int) WRITE_QUANTUM) {
            ret = ret ? ret : 5;
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 6;
    } else if (ret == 0 && (written_at(&fake, 0, NULL) != 0
                            || written_at(&fake, 1, NULL)
                            != WRITE_QUANTUM / 2
                            || !landed(0, 3 * WRITE_QUANTUM / 2, 9))) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief An append after held bytes lands after them, from the server's end
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_append_lands_after_held_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    char data[3 * SHORT_WRITE];
    unsigned int place;
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 10);

    if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, fp)
            != (int) SHORT_WRITE
            || ml_write(&fake.volume, data + SHORT_WRITE, SHORT_WRITE,
                        SHORT_WRITE, 0, fp) != (int) SHORT_WRITE) {
        ret = 2;
    }

    /* The append waits on the held write before the release, so the deferred
     * sender cannot send the held run ahead of it. */
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ret == 0 && start_write(&w, &fake.volume, fp, data + 2 * SHORT_WRITE,
                                SHORT_WRITE, 0, 1) != 0) {
        ret = 3;
    } else if (ret == 0 && await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (ret != 2 && ret != 3
            && (end_call(&w) != 0 || w.result != (int) SHORT_WRITE)
            && ret == 0) {
        ret = 5;
    } else if (ret == 0 && settle(fake.server) != 0) {
        ret = 6;
    } else if (ret == 0 && (written_at(&fake, 1, NULL) != SHORT_WRITE
                            || (place = recorded(&fake, afpWriteExt, 2))
                            == UINT_MAX
                            || !(fake.requests[place][1]
                                 & AFP_WRITE_FROM_END))) {
        ret = 7;
    } else if (ret == 0 && !landed(0, sizeof(data), 10)) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief fsync(2) lands the held bytes and their reply before its FPSyncFork
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_fsync_lands_held_bytes_first(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call c;
    char data[2 * SHORT_WRITE];
    unsigned int waits;
    unsigned int sync;
    int syncing = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 11);

    /* The first write's reply waits aside; the fake reads on. */
    if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, fp)
            != (int) SHORT_WRITE
            || ml_write(&fake.volume, data + SHORT_WRITE, SHORT_WRITE,
                        SHORT_WRITE, 0, fp) != (int) SHORT_WRITE
            || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    }

    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ret == 0 && start_call(&c, CASE_FSYNC, &fake.volume, fp, NULL, NULL)
            != 0) {
        ret = 3;
    } else if (ret == 0) {
        syncing = 1;

        if (await_call_or_arrival(&c, AFPC_POINT_CALL_WAIT, waits) != 0
                || points_count(&c.done) != 0
                || afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0
                || afp_fake_server_count(&fake, afpSyncFork) != 0) {
            ret = 4;
        }
    }

    afp_fake_server_release(&fake);

    if (syncing && (end_call(&c) != 0 || c.result != 0)) {
        ret = ret ? ret : 5;
    } else if (ret == 0 && ((sync = recorded(&fake, afpSyncFork, 0))
                            == UINT_MAX
                            || sync < recorded(&fake, afpWriteExt, 1)
                            || recorded(&fake, afpWriteExt, 1) == UINT_MAX)) {
        ret = 6;
    } else if (ret == 0 && !landed(0, sizeof(data), 11)) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief On a mount that flushes at its close, the close sends FPSyncFork
 *        after the held bytes' FPWriteExt, the fork dirty from their answers
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_flushed_close_syncs_after_held_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[2 * SHORT_WRITE];
    unsigned int sync;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_FLUSH_ON_CLOSE;
    fill(data, sizeof(data), 0, 12);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_close(&fake.volume, fp) != 0) {
        ret = 3;
    }

    fork_record_put(fp);
    fp = NULL;

    if (ret == 0 && ((sync = recorded(&fake, afpSyncFork, 0)) == UINT_MAX
                     || recorded(&fake, afpWriteExt, 0) > sync)) {
        ret = 4;
    } else if (ret == 0 && !landed(0, sizeof(data), 12)) {
        ret = 5;
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A close whose fork's held bytes cannot leave answers EIO, names the
 *        file in the log, and sends none of them
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_that_cannot_send_answers_eio(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 13);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 2;
    } else if (ml_flush(fp) != -EIO) {
        ret = 3;
    } else if (ml_close(&fake.volume, fp) != -EIO) {
        ret = 4;
    } else if (!warned("File 'file': 4096 written bytes lost: could not be "
                       "sent")) {
        ret = 5;
    }

    refuse_sends(NULL);
    fork_record_put(fp);

    if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 0
                     || afp_fake_server_count(&fake, afpCloseFork) != 1
                     || rings_behind_taken(fake.server) != 0)) {
        ret = 6;
    }

    stop_writing(&fake, NULL);
    return ret;
}

/*!
 * @brief With every write-behind entry taken the next fork's write goes
 *        through, and its fork takes no entry
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_full_ring_writes_through(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[AFP_RING_ENTRIES + 1];
    struct afp_file_info *last;
    struct case_call w;
    char data[SHORT_WRITE];
    char path[16];
    unsigned int opened = 0;
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(forks, 0, sizeof(forks));
    /* Files of their own, so no fork gates another. */
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 1, &forks[0]) != 0) {
        return 1;
    }

    opened = 1;
    fill(data, sizeof(data), 0, 14);

    while (opened <= AFP_RING_ENTRIES && ret == 0) {
        snprintf(path, sizeof(path), "/f%03u", opened);

        if (ml_open(&fake.volume, path, O_RDWR, &forks[opened]) != 0) {
            ret = 2;
        } else {
            opened++;
        }
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 1;
    pthread_mutex_unlock(&points_lock);

    /* Each holds its refused bytes, and so its entry. */
    for (unsigned int i = 0; i < AFP_RING_ENTRIES && ret == 0; i++) {
        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, forks[i])
                != (int) sizeof(data) || !forks[i]->behind) {
            ret = 3;
        }
    }

    hold_again(&fake, afpWriteExt);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);
    last = forks[AFP_RING_ENTRIES];

    if (ret == 0 && start_write(&w, &fake.volume, last, data, sizeof(data),
                                0, 0) != 0) {
        ret = 4;
    } else if (ret == 0) {
        /* Through: it waits for its own answer. */
        if (await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
            ret = 5;
        }

        afp_fake_server_release(&fake);

        if (end_call(&w) != 0 || w.result != (int) sizeof(data)
                || last->behind
                || rings_behind_taken(fake.server) != AFP_RING_ENTRIES) {
            ret = ret ? ret : 6;
        }
    }

    afp_fake_server_release(&fake);
    pthread_mutex_lock(&points_lock);
    refusing_all = 0;
    pthread_mutex_unlock(&points_lock);

    for (unsigned int i = 0; i < opened; i++) {
        ml_close(&fake.volume, forks[i]);
        fork_record_put(forks[i]);
    }

    if (ret == 0 && rings_behind_taken(fake.server) != 0) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, NULL);
    return ret;
}

/*!
 * @brief A write-behind entry's make that fails sends the write through, and
 *        the next write takes the entry made afresh and writes behind
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_make_writes_through(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 15);
    fail_makes(&fake.server->behind_ring);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || fp->behind
            || fake.server->behind_ring.made != 0
            || afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 2;
    }

    fail_makes(NULL);
    hold_again(&fake, afpWriteExt);

    if (ret == 0 && start_write(&w, &fake.volume, fp, data, sizeof(data),
                                SHORT_WRITE, 0) != 0) {
        ret = 3;
    } else if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    } else if (ret == 0 && (end_call(&w) != 0
                            || w.result != (int) sizeof(data)
                            || fake.server->behind_ring.made != 1)) {
        ret = 5;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A stat shows the length held bytes reach, and after a truncation the
 *        new length, the held bytes landed first
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_shows_held_bytes_and_a_truncation(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct stat st;
    char data[SHORT_WRITE];
    unsigned int setfork;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 2 * SHORT_WRITE, 16);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 2 * SHORT_WRITE, 0, fp)
            != (int) sizeof(data)) {
        ret = 2;
    } else if (ml_getattr(&fake.volume, "/file", &st) != 0
               || st.st_size != 3 * SHORT_WRITE) {
        ret = 3;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_ftruncate(&fake.volume, fp, SHORT_WRITE) != 0) {
        ret = 4;
    } else if (ret == 0 && ((setfork = recorded(&fake, afpSetForkParms, 0))
                            == UINT_MAX
                            || recorded(&fake, afpWriteExt, 0) > setfork)) {
        ret = 5;
    } else if (ret == 0 && (ml_getattr(&fake.volume, "/file", &st) != 0
                            || st.st_size != SHORT_WRITE)) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A read of a file nobody writes takes no write-behind ring's lock,
 *        with no entry taken and beside another file's held bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_of_an_unwritten_file_takes_no_lock(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *reader = NULL;
    char data[SHORT_WRITE];
    unsigned int locks;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.read_file = 1;
    fake.data_length = 2 * SHORT_WRITE;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 17);

    if (ml_open(&fake.volume, "/other", O_RDONLY, &reader) != 0) {
        reader = NULL;
        ret = 2;
    } else {
        locks = points_count(&counts[AFPC_POINT_RING_LOCK]);

        if (ml_read(&fake.volume, data, sizeof(data), 0, reader, &eof)
                != (int) sizeof(data)
                || points_count(&counts[AFPC_POINT_RING_LOCK]) != locks) {
            ret = 3;
        }

        refuse_sends(fp);

        if (ret == 0 && ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                != (int) sizeof(data)) {
            ret = 4;
        } else if (ret == 0 && (ml_read(&fake.volume, data, sizeof(data), 0,
                                        reader, &eof) != (int) sizeof(data)
                                || points_count(&counts[AFPC_POINT_RING_LOCK])
                                != locks)) {
            ret = 5;
        }

        refuse_sends(NULL);
        ml_close(&fake.volume, reader);
        fork_record_put(reader);
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A second writer of the file gates the first: its writes go through
 *        until the second closes, then write behind again
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_second_writer_gates_the_first(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *second = NULL;
    struct case_call w;
    char data[SHORT_WRITE];
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 18);

    if (ml_open(&fake.volume, "/file", O_RDWR, &second) != 0) {
        second = NULL;
        ret = 2;
    }

    hold_again(&fake, afpWriteExt);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ret == 0 && start_write(&w, &fake.volume, fp, data, sizeof(data), 0,
                                0) != 0) {
        ret = 3;
    } else if (ret == 0) {
        /* Through: it waits for its own answer. */
        if (await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
            ret = 4;
        }

        afp_fake_server_release(&fake);

        if (end_call(&w) != 0 || w.result != (int) sizeof(data)
                || fp->behind) {
            ret = ret ? ret : 5;
        }
    }

    if (second) {
        ml_close(&fake.volume, second);
        fork_record_put(second);
    }

    hold_again(&fake, afpWriteExt);

    if (ret == 0 && start_write(&w, &fake.volume, fp, data, sizeof(data), 0,
                                0) != 0) {
        ret = 6;
    } else if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 7;
    } else if (ret == 0 && (end_call(&w) != 0
                            || w.result != (int) sizeof(data))) {
        ret = 8;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 9;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A third writer that opens and closes beside two leaves both gated:
 *        the first writer's write still goes through
 *
 * @param[in] unnamed  1 for a first writer with no node ID and a third of
 *                     another file of its directory
 * @returns 0, or the number of the step that failed
 */
static int utest_a_writers_close_keeps_the_other_writers_gates(int unnamed)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *second = NULL;
    struct afp_file_info *third = NULL;
    struct case_call w;
    char data[SHORT_WRITE];
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = unnamed ? 0 : 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.params_cnid = 7;
    fake.cnid_by_name = (uint8_t) unnamed;
    fill(data, sizeof(data), 0, 19);

    if (ml_open(&fake.volume, "/file", O_RDWR, &second) != 0) {
        second = NULL;
        ret = 2;
    } else if (ml_open(&fake.volume, unnamed ? "/other" : "/file", O_RDWR,
                       &third) != 0) {
        third = NULL;
        ret = 3;
    } else {
        ml_close(&fake.volume, third);
        fork_record_put(third);
        hold_again(&fake, afpWriteExt);
        waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

        if (start_write(&w, &fake.volume, fp, data, sizeof(data), 0, 0)
                != 0) {
            ret = 4;
        } else {
            if (await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
                ret = 5;
            }

            afp_fake_server_release(&fake);

            if (end_call(&w) != 0 || w.result != (int) sizeof(data)) {
                ret = ret ? ret : 6;
            }
        }
    }

    if (second) {
        ml_close(&fake.volume, second);
        fork_record_put(second);
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A stat held after its cached read while a write's answer is taken
 *        answers from a read made after its drain: the written length
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_beside_an_answer_shows_the_write(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call s;
    struct stat st;
    static char data[WRITE_QUANTUM];
    unsigned int cached;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 20);

    /* The file's record, of its empty fork, in the cache. */
    if (ml_getattr(&fake.volume, "/file", &st) != 0 || st.st_size != 0) {
        ret = 2;
    }

    hold_again(&fake, afpWriteExt);

    if (ret == 0 && ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 3;
    } else if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 4;
    } else if (ret == 0) {
        cached = points_count(&counts[AFPC_POINT_STAT_CACHED]);
        hold_at(AFPC_POINT_STAT_CACHED, &fake.volume);

        if (start_call(&s, CASE_STAT, &fake.volume, NULL, "/file", NULL)
                != 0) {
            ret = 5;
        } else if (await_arrival(AFPC_POINT_STAT_CACHED, cached) != 0) {
            ret = 6;
        } else {
            /* The answer is taken and the entry given back meanwhile. */
            afp_fake_server_release(&fake);

            if (settle(fake.server) != 0 || fp->behind) {
                ret = 7;
            }

            let_go();

            if (end_call(&s) != 0 || s.result != 0
                    || s.st.st_size != (off_t) sizeof(data)) {
                ret = ret ? ret : 8;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A listing shows a file at the end its held bytes reach
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_shows_held_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_listing l;
    char name[101];
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 2;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    reset_points();
    memset(file_bytes, 0, sizeof(file_bytes));
    fake.written = file_bytes;
    fake.written_room = sizeof(file_bytes);

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = WRITE_QUANTUM;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    afp_fake_server_listed_name(name, 1, 6);
    name[6] = '\0';
    snprintf(data, sizeof(data), "/%s", name);
    fp = NULL;

    if (ml_start_deferred_sender(&fake.volume, 0, 4, 1) != 0
            || ml_open(&fake.volume, data, O_RDWR, &fp) != 0) {
        fp = NULL;
        ret = 2;
    }

    fill(data, sizeof(data), 0, 21);
    refuse_sends(fp);

    if (ret == 0 && ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 3;
    } else if (ret == 0 && ml_readdir(&fake.volume, "/", &l) != 0) {
        ret = 4;
    } else if (ret == 0 && (l.count < 1 || l.entries[0].cnid != 1001
                            || l.entries[0].size != sizeof(data)
                            || (l.count > 1 && l.entries[1].size != 0))) {
        ret = 5;
    }

    afp_listing_free(&l);
    refuse_sends(NULL);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A try that passes a held turn is answered at that turn's release:
 *        the held bytes leave with no further call
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_passed_turn_sends_the_held_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    struct dsi_post *post;
    char held[SHORT_WRITE];
    char elsewhere[SHORT_WRITE];
    unsigned int acts_before;
    unsigned int arrived;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(held, sizeof(held), 0, 22);
    fill(elsewhere, sizeof(elsewhere), ELSEWHERE, 22);
    refuse_sends(fp);

    if (ml_write(&fake.volume, held, sizeof(held), 0, 0, fp)
            != (int) sizeof(held) || !fp->behind) {
        ret = 2;
    } else {
        arrived = points_count(&counts[AFPC_POINT_BEHIND_HELD]);
        hold_at(AFPC_POINT_BEHIND_HELD, fp);

        if (start_write(&w, &fake.volume, fp, elsewhere, sizeof(elsewhere),
                        ELSEWHERE, 0) != 0) {
            ret = 3;
        } else if (await_arrival(AFPC_POINT_BEHIND_HELD, arrived) != 0) {
            ret = 4;
        } else {
            /* The act's try finds the turn held and passes it. */
            post = &fp->behind->post;
            afpc_dsi_post_queue(fake.server, &post, 1);

            if (await_port(fake.server) != 0) {
                ret = 5;
            }

            acts_before = points_count(&acts);
            hold_acts(1);
            let_go();

            /* Its held run's send refused, the write answers EIO. */
            if (end_call(&w) != 0 || w.result != -EIO) {
                ret = ret ? ret : 6;
            } else if (await_point_count(&acts, acts_before + 1) != 0) {
                ret = 7;
            }

            refuse_sends(NULL);
            hold_acts(0);
        }
    }

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 8;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 1
                            || !landed(0, sizeof(held), 22) || fp->behind)) {
        ret = 9;
    }

    if (ret != 0) {
        give_up_points();
    }

    refuse_sends(NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief Whether the case's log lines hold a text
 *
 * @param[in] text  the text
 * @returns 1 where they do, else 0
 */
static int was_logged(const char *text)
{
    int found;
    pthread_mutex_lock(&points_lock);
    found = strstr(logged, text) != NULL;
    pthread_mutex_unlock(&points_lock);
    return found;
}

/*!
 * @brief Mount a listening fake Netatalk server's volume that writes behind,
 *        and open its file for writing
 *
 * The caller zeroes the fake and sets its other fields first; the session's
 * quantum is WRITE_QUANTUM where it sets none.
 *
 * @param[in,out] fake       the fake server
 * @param[in]     readahead  the mount's readahead
 * @param[out]    volume     receives the volume
 * @param[out]    fp         receives the open file
 * @returns the connected server, or NULL where a step fails
 */
static struct afp_server *mount_counted(struct afp_fake_server *fake,
                                        unsigned int readahead,
                                        struct afp_volume **volume,
                                        struct afp_file_info **fp)
{
    struct afp_server *server;
    memset(file_bytes, 0, sizeof(file_bytes));
    fake->status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;
    fake->session_quantum = fake->session_quantum ? fake->session_quantum
                            : WRITE_QUANTUM;
    fake->written = file_bytes;
    fake->written_room = sizeof(file_bytes);

    if (afp_fake_server_listen(fake) != 0) {
        return NULL;
    }

    server = afp_fake_server_mount(fake, readahead, 4, 1, "/file", volume, fp);

    if (!server) {
        afp_fake_server_stop_listening(fake);
        return NULL;
    }

    /* The mark is the open's: the file opens again, sending no locks. */
    ml_close(*volume, *fp);
    fork_record_put(*fp);
    (*volume)->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    (*volume)->mapping = AFP_MAPPING_COMMON;

    if (ml_open(*volume, "/file", O_RDWR, fp) != 0) {
        afp_logout(server);
        afp_server_remove(server);
        afp_fake_server_stop_listening(fake);
        return NULL;
    }

    return server;
}

/*!
 * @brief mount_counted() for a mount that reads nothing ahead
 *
 * @param[in,out] fake    the fake server
 * @param[out]    volume  receives the volume
 * @param[out]    fp      receives the open file
 * @returns mount_counted()'s answer
 */
static struct afp_server *mount_writing(struct afp_fake_server *fake,
                                        struct afp_volume **volume,
                                        struct afp_file_info **fp)
{
    return mount_counted(fake, 0, volume, fp);
}

/*!
 * @brief Close a listening session's file, end the session and stop the fake
 *        server
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] server  the session's server
 * @param[in,out] volume  its volume
 * @param[in,out] fp      the file, or NULL
 */
static void unmount_writing(struct afp_fake_server *fake,
                            struct afp_server *server,
                            struct afp_volume *volume,
                            struct afp_file_info *fp)
{
    afp_fake_server_release(fake);

    if (fp) {
        ml_close(volume, fp);
        fork_record_put(fp);
    }

    afp_logout(server);
    afp_server_remove(server);
    afp_fake_server_stop_listening(fake);
}

/*!
 * @brief After a new session, a fork that held bytes fails, logged, to its
 *        close; one with all its writes answered fails its write alone
 *
 * @param[in] held  1 for bytes held at the forget
 * @returns 0, or the number of the step that failed
 */
static int utest_a_forgotten_fork(int held)
{
    static const char lost[] = "File 'file': written bytes not acknowledged "
                               "before the new session";
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    char data[SHORT_WRITE];
    unsigned int len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 23);
    refuse_sends(held ? fp : NULL);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || (!held && settle(server) != 0)) {
        ret = 2;
    }

    /* The deferred sender waits: the case's own write meets the forget. */
    hold_acts(1);
    /* The server refuses a token it did not give: a new session. */
    server->token.data[0] ^= 1;

    if (ret == 0 && drop_live_session(&fake) != 0) {
        ret = 3;
    } else if (ret == 0 && (afp_server_reconnect(server, mesg, &len,
                                                 sizeof(mesg)) != 0
                            || __atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE)
                            != 0)) {
        ret = 4;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_write(volume, data, sizeof(data), SHORT_WRITE, 0, fp)
            != -EIO) {
        ret = 5;
    } else if (ret == 0 && was_logged(lost) != held) {
        ret = 6;
    } else if (ret == 0 && (ml_flush(fp) != (held ? -EIO : 0)
                            || ml_close(volume, fp) != (held ? -EIO : 0))) {
        ret = 7;
    }

    fork_record_put(fp);
    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, NULL);
    return ret;
}

/*!
 * @brief A reconnect whose volume reopens without fixed directory IDs fails,
 *        its reason logged once, the volume attached and the server listed
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reconnect_detaches_no_volume(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN] = "";
    unsigned int len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    /* A detach that removed the server would free what the case reads. */
    afp_server_hold(server);
    server->token.data[0] ^= 1;

    if (drop_live_session(&fake) != 0) {
        ret = 2;
    } else {
        fake.volume_variable = 1;

        if (afp_server_reconnect(server, mesg, &len, sizeof(mesg)) != 1) {
            ret = 3;
        } else if (volume->attached != AFP_VOLUME_ATTACHED
                   || !server_still_valid(server)) {
            ret = 4;
        } else if (!was_logged("Volume vol does not support fixed "
                               "directories")) {
            ret = 5;
        } else if (strstr(mesg, "fixed directories")
                   || !strstr(mesg, "Could not mount vol")) {
            /* Its caller logs the message again, at WARNING. */
            ret = 6;
        }

        fake.volume_variable = 0;
    }

    /* The forgotten record, freed once by its release. */
    ml_close(volume, fp);
    fork_record_put(fp);

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, NULL);
    afp_server_release(server);
    return ret;
}

/*!
 * @brief The deferred sender's act on a fork whose held run is refused drops
 *        the write-behind entries' posts queued, and keeps the server's
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_act_keeps_the_servers_post(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *other = NULL;
    struct dsi_post *post;
    char data[SHORT_WRITE];
    unsigned int before;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 24);

    if (ml_open(&fake.volume, "/other", O_RDWR, &other) != 0) {
        other = NULL;
        ret = 2;
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 1;
    pthread_mutex_unlock(&points_lock);

    if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                     != (int) sizeof(data)
                     || ml_write(&fake.volume, data, sizeof(data), 0, 0,
                                 other) != (int) sizeof(data))) {
        ret = 3;
    } else if (ret == 0) {
        before = points_count(&acts);
        hold_acts(1);
        post = &fp->behind->post;
        afpc_dsi_post_queue(fake.server, &post, 1);
        post = &other->behind->post;
        afpc_dsi_post_queue(fake.server, &post, 1);
        post = &fake.server->post;
        afpc_dsi_post_queue(fake.server, &post, 1);

        if (await_point_count(&acts, before + 1) != 0) {
            ret = 4;
        }

        /* fp's refused send drops other's post; the server's post comes,
         * whose set brings fp's again, and other's, which fp drops again. */
        hold_acts(0);

        if (ret == 0 && (settle(fake.server) != 0
                         || points_count(&acts) != before + 3)) {
            ret = 5;
        }
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 0;
    pthread_mutex_unlock(&points_lock);

    if (other) {
        ml_close(&fake.volume, other);
        fork_record_put(other);
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief An entry given back with its post queued and taken by another file
 *        gives the deferred sender that file's work alone
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_entry_taken_again_brings_the_new_files_work(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *other = NULL;
    char data[SHORT_WRITE];
    char others[SHORT_WRITE];
    unsigned int before;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 25);
    fill(others, sizeof(others), ELSEWHERE, 25);
    before = points_count(&acts);
    hold_acts(1);

    if (ml_open(&fake.volume, "/other", O_RDWR, &other) != 0) {
        other = NULL;
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data)) {
        ret = 3;
    } else if (await_point_count(&acts, before + 1) != 0) {
        /* Its reply queued entry 0's post, which the held act took. */
        ret = 4;
    } else if (ml_flush(fp) != 0 || fp->behind) {
        ret = 5;
    } else {
        refuse_sends(other);

        if (ml_write(&fake.volume, others, sizeof(others), ELSEWHERE, 0,
                     other) != (int) sizeof(others)
                || !other->behind || other->behind->number != 0) {
            ret = 6;
        }

        refuse_sends(NULL);
    }

    hold_acts(0);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 7;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                            || written_at(&fake, 1, NULL) != ELSEWHERE
                            || !landed(ELSEWHERE, sizeof(others), 25)
                            || other->behind)) {
        ret = 8;
    }

    if (other) {
        ml_close(&fake.volume, other);
        fork_record_put(other);
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief An act's reference outlives the unmount's free of its fork: its try
 *        finds nothing held, and its put frees the record
 *
 * Run under AddressSanitizer too.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_acts_reference_outlives_the_free(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[2 * SHORT_WRITE];
    unsigned int arrived;
    unsigned int closed;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 26);

    if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, fp)
            != (int) SHORT_WRITE
            || ml_write(&fake.volume, data + SHORT_WRITE, SHORT_WRITE,
                        SHORT_WRITE, 0, fp) != (int) SHORT_WRITE) {
        ret = 2;
    } else {
        arrived = points_count(&counts[AFPC_POINT_BEHIND_ACT]);
        hold_at(AFPC_POINT_BEHIND_ACT, fp);
        afp_fake_server_release(&fake);

        if (await_arrival(AFPC_POINT_BEHIND_ACT, arrived) != 0) {
            ret = 3;
        } else {
            /* The free let the held bytes go, and closed the fork. */
            if (remove_fork_list(&fake.volume) != 1
                    || (closed = recorded(&fake, afpCloseFork, 0))
                    == UINT_MAX) {
                ret = 4;
            }

            /* The free put the open's reference. */
            fp = NULL;
        }

        let_go();

        if (ret == 0 && (settle(fake.server) != 0
                         || afp_fake_server_count(&fake, afpWriteExt) != 1
                         || recorded(&fake, afpWriteExt, 0) > closed)) {
            ret = 5;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A rename rewrites a fork's entry: a time set by the new name drains
 *        it by the name's hash, answering EIO while the bytes stay held
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_rename_carries_the_entry_to_the_new_name(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call r;
    struct utimbuf times = { 0, 1000000 };
    struct stat st;
    char data[SHORT_WRITE];
    unsigned int arrived;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 27);

    /* The cache holds the file's record and the new name's absence, so the
     * rename is a move. */
    if (ml_getattr(&fake.volume, "/file", &st) != 0) {
        ret = 2;
    } else {
        dir_cache_insert_negative(&fake.volume, AFP_ROOT_DID, "c",
                                  dir_cache_changes(&fake.volume));
        arrived = points_count(&counts[AFPC_POINT_RENAME_LOCK]);
        hold_at(AFPC_POINT_RENAME_LOCK, &fake.volume);

        if (start_call(&r, CASE_RENAME, &fake.volume, NULL, "/file", "/c")
                != 0) {
            ret = 3;
        } else {
            if (await_arrival(AFPC_POINT_RENAME_LOCK, arrived) != 0) {
                ret = 4;
            } else {
                /* Past the rename's drains: bytes held with none out. */
                refuse_sends(fp);

                if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                        != (int) sizeof(data) || !fp->behind) {
                    ret = 5;
                }
            }

            let_go();

            if (end_call(&r) != 0 || r.result != 0) {
                ret = ret ? ret : 6;
            }
        }
    }

    if (ret == 0 && (recorded(&fake, afpMoveAndRename, 0) == UINT_MAX
                     || recorded(&fake, afpExchangeFiles, 0) != UINT_MAX)) {
        ret = 7;
    } else if (ret == 0) {
        /* With no record of the name, the drain finds the fork by its
         * directory and the name's hash. */
        dir_cache_remove(&fake.volume, AFP_ROOT_DID, "c");

        if (ml_utime(&fake.volume, "/c", &times) != -EIO
                || recorded(&fake, afpSetFileDirParms, 0) != UINT_MAX) {
            ret = 8;
        }
    }

    refuse_sends(NULL);

    if (ret == 0 && (ml_flush(fp) != 0
                     || settle(fake.server) != 0
                     || !landed(0, sizeof(data), 27))) {
        ret = 9;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A stat shows a file's own length beside the held bytes of a fork
 *        with no node ID of another file of its folder
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_ignores_another_files_unnamed_fork(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct stat st;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    reset_points();

    /* The file opens with no node ID: its entry is keyed 1. */
    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 2 * SHORT_WRITE, 28);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 2 * SHORT_WRITE, 0, fp)
            != (int) sizeof(data) || !fp->behind || fp->cnid != 0) {
        ret = 2;
    } else {
        fake.params_cnid = 9;

        if (ml_getattr(&fake.volume, "/other", &st) != 0 || st.st_size != 0) {
            ret = 3;
        }
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_flush(fp) != 0) {
        ret = 4;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A stream of writes of 1 MiB to one file wakes the deferred sender
 *        once, after its last write
 *
 * Each write's last piece is answered after the next write has taken the
 * turn, as the next FUSE write comes before a reply on any real link.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stream_of_writes_wakes_the_port_little(void)
{
    static char data[1024U * 1024U];
    const unsigned int writes = 4;
    const uint8_t pieces = sizeof(data) / WRITE_QUANTUM;
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    uint64_t posts;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.hold_skip = pieces - 1;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 29);
    posts = port_posts(fake.server);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    }

    for (unsigned int i = 1; i < writes && ret == 0; i++) {
        unsigned int taken = points_count(&counts[AFPC_POINT_BEHIND_HELD]);
        fake.hold_skip = pieces - 1;

        if (start_write(&w, &fake.volume, fp, data, sizeof(data),
                        (off_t) i * (off_t) sizeof(data), 0) != 0) {
            ret = 3;
        } else {
            if (await_arrival(AFPC_POINT_BEHIND_HELD, taken) != 0) {
                ret = 4;
            }

            afp_fake_server_release_aside(&fake);

            if (end_call(&w) != 0 || w.result != (int) sizeof(data)
                    || afp_fake_server_wait_held(&fake) != 0) {
                ret = ret ? ret : 5;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(fake.server) != 0
                     || port_posts(fake.server) - posts != 1)) {
        ret = 6;
    } else if (ret == 0 && (ml_flush(fp) != 0 || fp->behind)) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A drain of a held run over a write on its way sends nothing until
 *        that write is answered
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_drain_waits_for_the_write_it_overlaps(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call c;
    char first[SHORT_WRITE];
    char second[SHORT_WRITE];
    unsigned int sends;
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(first, sizeof(first), 0, 30);
    fill(second, sizeof(second), SHORT_WRITE / 2, 31);

    /* The second write, over the first's second half, is held behind it. */
    if (ml_write(&fake.volume, first, sizeof(first), 0, 0, fp)
            != (int) sizeof(first)
            || ml_write(&fake.volume, second, sizeof(second), SHORT_WRITE / 2,
                        0, fp) != (int) sizeof(second)
            || !fp->behind || fp->behind->len != sizeof(second)) {
        ret = 2;
    } else {
        sends = points_count(&counts[AFPC_POINT_BEHIND_SEND]);
        waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

        if (start_call(&c, CASE_FSYNC, &fake.volume, fp, NULL, NULL) != 0) {
            ret = 3;
        } else {
            if (await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
                ret = 4;
            } else if (points_count(&counts[AFPC_POINT_BEHIND_SEND]) != sends) {
                ret = 5;
            }

            afp_fake_server_release(&fake);

            if (end_call(&c) != 0 || c.result != 0) {
                ret = ret ? ret : 6;
            }
        }
    }

    if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                     || !landed(0, SHORT_WRITE / 2, 30)
                     || !landed(SHORT_WRITE / 2, sizeof(second), 31))) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
        afp_fake_server_release(&fake);
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A second fork's write over the first's unsent bytes answers EIO,
 *        sending nothing; the first's land once its sends leave
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_gated_write_over_unsent_bytes_fails(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *second = NULL;
    char data[SHORT_WRITE];
    char others[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 32);
    fill(others, sizeof(others), 0, 33);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || !fp->behind) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/file", O_RDWR, &second) != 0) {
        second = NULL;
        ret = 3;
    } else if (ml_write(&fake.volume, others, sizeof(others), 0, 0, second)
               != -EIO || afp_fake_server_count(&fake, afpWriteExt) != 0) {
        ret = 4;
    }

    refuse_sends(NULL);

    if (ret == 0 && (ml_flush(fp) != 0
                     || settle(fake.server) != 0
                     || afp_fake_server_count(&fake, afpWriteExt) != 1
                     || !landed(0, sizeof(data), 32))) {
        ret = 5;
    }

    if (second) {
        ml_close(&fake.volume, second);
        fork_record_put(second);
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A truncation by path, through a fork of its own, lands another
 *        fork's held bytes first: the server's file ends at the new length
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_truncation_by_path_drains_the_files_forks(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 34);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || !fp->behind) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_truncate(&fake.volume, "/file", SHORT_WRITE / 4) != 0) {
        ret = 3;
    } else if (ret == 0 && (ml_flush(fp) != 0
                            || settle(fake.server) != 0
                            || fake.data_length != SHORT_WRITE / 4)) {
        ret = 4;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief An O_TRUNC open that cannot land a writer's bytes fails, the gate
 *        clear: the writer's next short write returns before its reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_truncating_open_clears_the_gate(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *truncating = NULL;
    struct case_call w;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 35);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, SHORT_WRITE / 2, 0, 0, fp)
            != (int)(SHORT_WRITE / 2) || !fp->behind) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/file", O_RDWR | O_TRUNC, &truncating)
               != -EIO) {
        ret = 3;
    }

    refuse_sends(NULL);
    hold_again(&fake, afpWriteExt);

    /* It joins the held run and sends it whole. */
    if (ret == 0 && start_write(&w, &fake.volume, fp, data + SHORT_WRITE / 2,
                                SHORT_WRITE / 2, SHORT_WRITE / 2, 0) != 0) {
        ret = 4;
    } else if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 5;
    } else if (ret == 0 && (end_call(&w) != 0
                            || w.result != (int)(SHORT_WRITE / 2))) {
        ret = 6;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(fake.server) != 0
                     || !landed(0, sizeof(data), 35))) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief With a fork's newest write answered before an older one, the
 *        deferred sender acts once, then waits for the older reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_newer_answer_wakes_the_port_once(void)
{
    static char newer[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char older[SHORT_WRITE];
    uint64_t posts;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The first write's reply waits aside while the second's is answered. */
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(older, sizeof(older), 0, 36);
    fill(newer, sizeof(newer), ELSEWHERE, 36);
    posts = port_posts(fake.server);
    /* The deferred sender acts after the writer's release: an act that met
     * the writer's turn would pass it, and the release would post again. */
    hold_acts(1);

    if (ml_write(&fake.volume, older, sizeof(older), 0, 0, fp)
            != (int) sizeof(older)
            || ml_write(&fake.volume, newer, sizeof(newer), ELSEWHERE, 0, fp)
            != (int) sizeof(newer)
            || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    }

    hold_acts(0);

    if (ret == 0 && (settle(fake.server) != 0
                     || port_posts(fake.server) - posts != 1)) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(fake.server) != 0
                     || port_posts(fake.server) - posts != 2 || fp->behind)) {
        ret = 4;
    } else if (ret == 0 && (!landed(0, sizeof(older), 36)
                            || !landed(ELSEWHERE, sizeof(newer), 36))) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A reply that lands while the writer holds the turn, before its arm,
 *        brings the held bytes with no further call: the arm finds it done
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reply_before_the_arm_brings_the_held_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    char data[2 * SHORT_WRITE];
    unsigned int arrived;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 37);

    if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, fp)
            != (int) SHORT_WRITE || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else {
        arrived = points_count(&counts[AFPC_POINT_BEHIND_HELD]);
        hold_at(AFPC_POINT_BEHIND_HELD, fp);

        if (start_write(&w, &fake.volume, fp, data + SHORT_WRITE, SHORT_WRITE,
                        SHORT_WRITE, 0) != 0) {
            ret = 3;
        } else {
            if (await_arrival(AFPC_POINT_BEHIND_HELD, arrived) != 0) {
                ret = 4;
            }

            /* Under the second write's turn the reply lands, and is read. */
            afp_fake_server_release(&fake);

            if (ret == 0
                    && afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL)
                    != 0) {
                ret = 5;
            }

            let_go();

            if (end_call(&w) != 0 || w.result != (int) SHORT_WRITE) {
                ret = ret ? ret : 6;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 7;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                            || written_at(&fake, 1, NULL) != SHORT_WRITE
                            || !landed(0, sizeof(data), 37) || fp->behind)) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief On a mount whose deferred sender could not be made, a short write
 *        goes through: it returns only after its reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_mount_with_no_sender_writes_through(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct case_call w;
    char data[SHORT_WRITE];
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(file_bytes, 0, sizeof(file_bytes));
    fake.written = file_bytes;
    fake.written_room = sizeof(file_bytes);
    fake.hold = afpWriteExt;
    reset_points();

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = WRITE_QUANTUM;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fill(data, sizeof(data), 0, 38);
    fail_sender_makes(EAGAIN);

    if (ml_start_deferred_sender(&fake.volume, 0, 4, 1) != -EAGAIN) {
        ret = 2;
    }

    fail_sender_makes(0);

    if (ret == 0 && ml_open(&fake.volume, "/file", O_RDWR, &fp) != 0) {
        fp = NULL;
        ret = 3;
    } else if (ret == 0) {
        waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

        if (start_write(&w, &fake.volume, fp, data, sizeof(data), 0, 0)
                != 0) {
            ret = 4;
        } else {
            if (await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
                ret = 5;
            }

            afp_fake_server_release(&fake);

            if (end_call(&w) != 0 || w.result != (int) sizeof(data)
                    || fp->behind) {
                ret = ret ? ret : 6;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && !landed(0, sizeof(data), 38)) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief On a mount that locks, a close's FPCloseFork leaves while the fork is
 *        still listed
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_locking_close_unlists_after_its_closefork(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.inspect = afpCloseFork;
    reset_points();

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.volume.mapping = AFP_MAPPING_COMMON;

    if (ml_start_deferred_sender(&fake.volume, 0, 4, 1) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &fp) != 0) {
        fp = NULL;
        ret = 2;
    } else if (ml_close(&fake.volume, fp) != 0) {
        ret = 3;
    } else if (!fake.inspected) {
        ret = 4;
    }

    if (fp) {
        fork_record_put(fp);
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief After a new session, a listing shows the server's length for a fork
 *        that held bytes, its number 0
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_after_a_new_session_shows_the_servers_length(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_listing l;
    char mesg[MAX_ERROR_LEN];
    char data[SHORT_WRITE];
    unsigned int len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 39);
    refuse_sends(fp);
    /* The deferred sender waits, so the held bytes meet the new session. */
    hold_acts(1);
    server->token.data[0] ^= 1;

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || !fp->behind) {
        ret = 2;
    } else if (drop_live_session(&fake) != 0
               || afp_server_reconnect(server, mesg, &len, sizeof(mesg)) != 0
               || __atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE) != 0) {
        ret = 3;
    } else if (ml_readdir(volume, "/", &l) != 0 || l.count != 1
               || l.entries[0].cnid != 1001 || l.entries[0].size != 0) {
        ret = 4;
    }

    afp_listing_free(&l);
    refuse_sends(NULL);
    ml_close(volume, fp);
    fork_record_put(fp);
    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, NULL);
    return ret;
}

/*!
 * @brief A listing beside a fork whose writes the server refused shows the
 *        server's length, while the second refusal waits aside
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_beside_refused_writes_shows_the_servers_length(void)
{
    static char data[2 * WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_listing l;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;
    fake.hold_skip = 1;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 41);

    /* Two pieces of one call, so both are on their way before an answer is
     * taken; the barrier reads the first refusal, the next write takes it. */
    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || afp_fake_server_wait_held(&fake) != 0
            || afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, SHORT_WRITE, sizeof(data), 0, fp)
               != -ENOSPC) {
        ret = 3;
    } else if (ml_readdir(&fake.volume, "/", &l) != 0 || l.count != 1
               || l.entries[0].cnid != 1001 || l.entries[0].size != 0) {
        ret = 4;
    }

    afp_listing_free(&l);
    afp_fake_server_release(&fake);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A listing beside a fork whose write was answered shows the listed
 *        length, which the fork's own open did not tell
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_beside_an_answered_write_keeps_its_length(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_listing l;
    char data[10];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    fake.data_length = 1000;
    fake.open_no_length = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 42);
    /* The answer comes and its act waits: the entry is still taken. */
    hold_acts(1);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)
            || afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0
            || !fp->behind) {
        ret = 2;
    } else if (ml_readdir(&fake.volume, "/", &l) != 0 || l.count != 1
               || l.entries[0].cnid != 1001 || l.entries[0].size != 1000) {
        ret = 3;
    }

    afp_listing_free(&l);
    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A read of a file nobody writes takes no fork's turn, its own fork
 *        open for writing and another file's fork holding bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_of_an_unwritten_file_takes_no_turn(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *other = NULL;
    char data[SHORT_WRITE];
    unsigned int takes;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.read_file = 1;
    fake.data_length = SHORT_WRITE;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 40);

    if (ml_open(&fake.volume, "/other", O_RDWR, &other) != 0) {
        other = NULL;
        ret = 2;
    } else {
        refuse_sends(other);

        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, other)
                != (int) sizeof(data) || !other->behind) {
            ret = 3;
        } else {
            takes = points_count(&counts[AFPC_POINT_TURN_TAKE]);

            if (ml_read(&fake.volume, data, sizeof(data), 0, fp, &eof)
                    != (int) sizeof(data)
                    || points_count(&counts[AFPC_POINT_TURN_TAKE]) != takes) {
                ret = 4;
            }
        }

        refuse_sends(NULL);
        ml_close(&fake.volume, other);
        fork_record_put(other);
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A drain held between its count's load and the ring's lock, while
 *        entry 0 changes hands, still finds the file's fork in entry 1
 *
 * @param[in] stat  1 for a stat's drain, the cache holding the file's record,
 *                  0 for a read's past the server's length
 * @returns 0, or the number of the step that failed
 */
static int utest_a_drain_finds_an_entry_past_one_taken_again(int stat)
{
    struct afp_fake_server fake;
    struct afp_file_info *x;
    struct afp_file_info *w = NULL;
    struct afp_file_info *r = NULL;
    struct afp_file_info *h = NULL;
    struct case_call c;
    struct stat st;
    char data[2 * SHORT_WRITE];
    char got[SHORT_WRITE];
    unsigned int arrived;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.file_params = 1;
    fake.read_file = 1;
    fake.read_written = 1;
    reset_points();
    /* The acts wait throughout: each entry changes hands at the case's call. */
    hold_acts(1);

    if (start_writing(&fake, 4, &x) != 0) {
        hold_acts(0);
        return 1;
    }

    fill(data, sizeof(data), 0, 43);

    if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, x)
            != (int) SHORT_WRITE || !x->behind || x->behind->number != 0) {
        ret = 2;
    } else if (ml_open(&fake.volume, "/f", O_RDWR, &w) != 0
               || ml_open(&fake.volume, "/f", O_RDONLY, &r) != 0
               || (stat && ml_getattr(&fake.volume, "/f", &st) != 0)) {
        ret = 3;
    } else {
        /* W's second write is held behind its first, whose reply then comes. */
        hold_again(&fake, afpWriteExt);

        if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, w)
                != (int) SHORT_WRITE
                || ml_write(&fake.volume, data + SHORT_WRITE, SHORT_WRITE,
                            SHORT_WRITE, 0, w) != (int) SHORT_WRITE
                || !w->behind || w->behind->number != 1
                || w->behind->len != SHORT_WRITE) {
            ret = 4;
        }

        afp_fake_server_release(&fake);

        if (ret == 0
                && (afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0
                    || ml_flush(x) != 0 || x->behind)) {
            ret = 5;
        }
    }

    if (ret == 0) {
        arrived = points_count(&counts[AFPC_POINT_RING_LOCK]);
        hold_at(AFPC_POINT_RING_LOCK, &fake.server->behind_ring);

        if (stat ? start_call(&c, CASE_STAT, &fake.volume, NULL, "/f", NULL)
                != 0 : start_read(&c, &fake.volume, r, got, sizeof(got),
                                  SHORT_WRITE) != 0) {
            ret = 6;
        } else {
            if (await_arrival(AFPC_POINT_RING_LOCK, arrived) != 0) {
                ret = 7;
            } else if (ml_open(&fake.volume, "/h", O_RDWR, &h) != 0) {
                h = NULL;
                ret = 8;
            } else {
                refuse_sends(h);

                if (ml_write(&fake.volume, data, SHORT_WRITE, ELSEWHERE, 0, h)
                        != (int) SHORT_WRITE || !h->behind
                        || h->behind->number != 0) {
                    ret = 9;
                }
            }

            let_go();

            if (end_call(&c) != 0
                    || (stat ? c.result != 0
                        || c.st.st_size != (off_t)(2 * SHORT_WRITE)
                        : c.result != (int) SHORT_WRITE
                        || memcmp(got, data + SHORT_WRITE, SHORT_WRITE) != 0)) {
                ret = ret ? ret : 10;
            }
        }
    }

    refuse_sends(NULL);
    hold_acts(0);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 11;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, r, h);
    stop_writing(&fake, x);
    return ret;
}

/* Legs of the exchange that carries an entry to the other name */
#define CARRIED_READ 0
#define CARRIED_STAT 1
#define CARRIED_UNNAMED 2

/*!
 * @brief An exchange of a name a fork holds bytes under in another spelling
 *        carries its entry to the other name, whose read or stat lands them
 *
 * The exchange's drains by name miss the fork, so its entry crosses the call.
 *
 * @param[in] leg  CARRIED_READ or CARRIED_STAT (of no record) on Netatalk, or
 *                 CARRIED_UNNAMED, a read where the moved fork has no node ID
 * @returns 0, or the number of the step that failed
 */
static int utest_an_exchange_carries_the_entry(int leg)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *w = NULL;
    struct afp_file_info *r = NULL;
    struct stat st;
    char data[2 * SHORT_WRITE];
    char got[SHORT_WRITE];
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.file_params = 1;
    fake.read_file = 1;
    fake.read_written = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    if (leg == CARRIED_UNNAMED) {
        fake.server->server_type = AFPC_SERVER_TYPE_UNKNOWN;
    }

    fill(data, sizeof(data), 0, 44);
    /* The second write held behind the first, whose reply then comes; the
     * acts wait, so the bytes cross the exchange. */
    hold_acts(1);
    hold_again(&fake, afpWriteExt);

    if (ml_open(&fake.volume, "/Data", O_RDWR, &w) != 0) {
        w = NULL;
        ret = 2;
    } else if (ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, w)
               != (int) SHORT_WRITE
               || ml_write(&fake.volume, data + SHORT_WRITE, SHORT_WRITE,
                           SHORT_WRITE, 0, w) != (int) SHORT_WRITE
               || !w->behind || w->behind->len != SHORT_WRITE) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0
                     || ml_exchange(&fake.volume, "/data", "/b") != 0
                     || w->behind->len != SHORT_WRITE)) {
        ret = 4;
    } else if (ret == 0 && leg == CARRIED_STAT) {
        if (ml_getattr(&fake.volume, "/b", &st) != 0
                || st.st_size != (off_t)(2 * SHORT_WRITE)) {
            ret = 5;
        }
    } else if (ret == 0 && ml_open(&fake.volume, "/b", O_RDONLY, &r) != 0) {
        r = NULL;
        ret = 6;
    } else if (ret == 0 && (ml_read(&fake.volume, got, sizeof(got),
                                    SHORT_WRITE, r, &eof) != (int) sizeof(got)
                            || memcmp(got, data + SHORT_WRITE, sizeof(got))
                            != 0)) {
        ret = 7;
    }

    hold_acts(0);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, r, NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A writer under another spelling of a moved fork's new name, the fork
 *        given no node ID, lands its bytes over the fork's held ones
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_writer_under_another_spelling_gates_the_moved_fork(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *w = NULL;
    struct afp_file_info *n = NULL;
    struct case_call c;
    char held[2 * SHORT_WRITE];
    char over[SHORT_WRITE];
    unsigned int waits = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.file_params = 1;
    /* The moved fork's first reply waits aside through the exchange. */
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_UNKNOWN;
    fill(held, sizeof(held), 0, 45);
    fill(over, sizeof(over), SHORT_WRITE, 46);
    hold_again(&fake, afpWriteExt);

    if (ml_open(&fake.volume, "/data", O_RDWR, &w) != 0) {
        w = NULL;
        ret = 2;
    } else if (ml_write(&fake.volume, held, SHORT_WRITE, 0, 0, w)
               != (int) SHORT_WRITE
               || ml_write(&fake.volume, held + SHORT_WRITE, SHORT_WRITE,
                           SHORT_WRITE, 0, w) != (int) SHORT_WRITE
               || afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else if (ml_exchange(&fake.volume, "/Data", "/b") != 0 || w->cnid != 0
               || w->behind->len != SHORT_WRITE) {
        ret = 4;
    } else if (ml_open(&fake.volume, "/B", O_RDWR, &n) != 0) {
        n = NULL;
        ret = 5;
    } else {
        waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

        if (start_write(&c, &fake.volume, n, over, sizeof(over), SHORT_WRITE,
                        0) != 0) {
            ret = 6;
        }
    }

    if (ret == 0) {
        /* The gated writer waits, or a writer the gate missed has written,
         * before the moved fork's bytes may land. */
        int waited = await_call_or_arrival(&c, AFPC_POINT_CALL_WAIT, waits);
        afp_fake_server_release(&fake);

        if (end_call(&c) != 0 || c.result != (int) sizeof(over)
                || ml_fsync(&fake.volume, w) != 0
                || ml_fsync(&fake.volume, n) != 0) {
            ret = 7;
        } else if (!landed(SHORT_WRITE, sizeof(over), 46)) {
            ret = 8;
        } else if (waited != 0) {
            ret = 9;
        }
    }

    afp_fake_server_release(&fake);

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, n, NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief An exchange left unanswered keeps the name of a fork it found by node
 *        ID under another spelling: a listing raises the fork's held end
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_unanswered_exchange_keeps_a_forks_name(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *w = NULL;
    struct afp_listing l;
    struct case_call x;
    char name[110];
    char spelling[110];
    char data[SHORT_WRITE];
    int exchanging = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    /* The listed file, and another spelling of its name */
    name[0] = '/';
    afp_fake_server_listed_name(name + 1, 1, 6);
    snprintf(spelling, sizeof(spelling), "/E%s", name + 2);
    fill(data, sizeof(data), 0, 126);
    /* The deferred sender waits, so the bytes stay held to the listing. */
    hold_acts(1);

    if (ml_open(volume, name, O_RDWR, &w) != 0) {
        w = NULL;
        ret = 2;
    } else {
        refuse_sends(w);

        if (ml_write(volume, data, sizeof(data), 0, 0, w) != (int) sizeof(data)
                || !w->behind) {
            ret = 3;
        }

        refuse_sends(NULL);
    }

    hold_again(&fake, afpExchangeFiles);

    if (ret == 0 && start_call(&x, CASE_EXCHANGE, volume, NULL, spelling,
                               "/b") != 0) {
        ret = 4;
    } else if (ret == 0) {
        exchanging = 1;

        /* The drop leaves the held exchange unanswered. */
        if (afp_fake_server_wait_held(&fake) != 0
                || drop_live_session(&fake) != 0) {
            ret = 5;
        }

        afp_fake_server_release(&fake);
    }

    if (exchanging && end_call(&x) != 0) {
        ret = ret ? ret : 6;
    } else if (ret == 0 && (x.result == 0 || w->cnid != 0 || !w->behind
                            || w->behind->len != sizeof(data))) {
        ret = 7;
    } else if (ret == 0 && (ml_readdir(volume, "/", &l) != 0 || l.count != 1
                            || l.entries[0].size != sizeof(data))) {
        ret = 8;
    }

    afp_listing_free(&l);
    afp_fake_server_release(&fake);
    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    close_forks(volume, w, NULL, NULL);
    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A done exchange on Netatalk gives each moved fork its new name's node
 *        ID: it writes behind beside a reader of another file reading ahead
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_done_exchange_gives_the_new_names_node_ids(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *a = NULL;
    struct afp_file_info *b = NULL;
    struct afp_file_info *r = NULL;
    struct case_call c;
    static char got[64U * 1024U];
    char data[SHORT_WRITE];
    unsigned int cnid_a = 0;
    unsigned int cnid_b = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(file_bytes, 0, sizeof(file_bytes));
    fake.written = file_bytes;
    fake.written_room = sizeof(file_bytes);
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.file_params = 1;
    fake.read_file = 1;
    fake.data_length = 8 * WRITE_QUANTUM;
    fake.params_date = htonl(1000);
    /* The writer's reply waits aside while the reader's are answered. */
    fake.hold_aside = 1;
    reset_points();

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = WRITE_QUANTUM;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fill(data, sizeof(data), 0, 47);

    if (ml_start_deferred_sender(&fake.volume, 4, 4, 1) != 0
            || ml_open(&fake.volume, "/a", O_RDWR, &a) != 0
            || ml_open(&fake.volume, "/b", O_RDWR, &b) != 0) {
        ret = 2;
    } else {
        cnid_a = a->cnid;
        cnid_b = b->cnid;

        if (ml_exchange(&fake.volume, "/a", "/b") != 0 || a->cnid != cnid_b
                || b->cnid != cnid_a) {
            ret = 3;
        } else if (ml_open(&fake.volume, "/c", O_RDONLY, &r) != 0) {
            ret = 4;
        }
    }

    if (ret == 0) {
        hold_again(&fake, afpWriteExt);

        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, a)
                != (int) sizeof(data) || afp_fake_server_wait_held(&fake) != 0
                || !a->behind) {
            ret = 5;
        } else if (start_read(&c, &fake.volume, r, got, sizeof(got), 0) != 0) {
            ret = 6;
        } else {
            /* Gated by a, the read would wait for a's reply in its drain. */
            int ended = end_call(&c);
            afp_fake_server_release(&fake);

            if (ended != 0 && end_call(&c) != 0) {
                return 7;
            }

            if (ended != 0 || c.result != (int) sizeof(got) || !r->window) {
                ret = 7;
            }
        }

        afp_fake_server_release(&fake);
    }

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, a, b, r);
    afp_fake_server_stop(&fake);
    return ret;
}

/* The length of the file a mount that reads ahead and writes behind opens */
#define BOTH_LENGTH (8U * WRITE_QUANTUM)
/* Where the reader's window holds a place its first read did not reach */
#define BOTH_PLACE (2U * WRITE_QUANTUM)

/*!
 * @brief Open a session on a fake Netatalk server that reads back the bytes
 *        written, its mount reading ahead and writing behind, and two forks
 *
 * The caller zeroes the fake and sets the points and its own fields first.
 *
 * @param[in,out] fake    the fake server
 * @param[in]     writes  the writer's path, or NULL for none
 * @param[in]     reads   the reader's path
 * @param[out]    w       receives the writer, or NULL
 * @param[out]    r       receives the reader
 * @returns 0, or -1 where a step fails, the session stopped
 */
static int start_both(struct afp_fake_server *fake, const char *writes,
                      const char *reads, struct afp_file_info **w,
                      struct afp_file_info **r)
{
    memset(file_bytes, 0, sizeof(file_bytes));
    fake->written = file_bytes;
    fake->written_room = sizeof(file_bytes);
    fake->params_cnid = 7;
    fake->file_params = 1;
    fake->read_file = 1;
    fake->read_written = 1;
    fake->data_length = fake->data_length ? fake->data_length : BOTH_LENGTH;
    fake->params_date = htonl(1000);
    *w = NULL;
    *r = NULL;

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    fake->server->quantum = WRITE_QUANTUM;
    fake->server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake->volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    fake->volume.mapping = AFP_MAPPING_COMMON;

    if (ml_start_deferred_sender(&fake->volume, 4, 4, 1) != 0
            || (writes && ml_open(&fake->volume, writes, O_RDWR, w) != 0)) {
        *w = NULL;
    } else if (ml_open(&fake->volume, reads, O_RDONLY, r) != 0) {
        *r = NULL;
    } else {
        return 0;
    }

    close_forks(&fake->volume, *w, NULL, NULL);
    afp_fake_server_stop(fake);
    return -1;
}

/*!
 * @brief A read begun after a write returned, the write's answer taken and
 *        held before its close, returns the written bytes, not its window's
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_beside_an_answers_close_has_the_written_bytes(void)
{
    static char first[64U * 1024U];
    struct afp_fake_server fake;
    struct afp_file_info *w;
    struct afp_file_info *r;
    struct case_call c;
    char data[SHORT_WRITE];
    char got[SHORT_WRITE];
    unsigned int arrived;
    unsigned int waits;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_both(&fake, "/file", "/file", &w, &r) != 0) {
        return 1;
    }

    fill(data, sizeof(data), BOTH_PLACE, 48);

    /* The window's places past the first read hold the bytes from before. */
    if (ml_read(&fake.volume, first, sizeof(first), 0, r, &eof)
            != (int) sizeof(first) || !r->window || settle(fake.server) != 0) {
        ret = 2;
    } else {
        arrived = points_count(&counts[AFPC_POINT_BEHIND_ANSWER]);
        hold_at(AFPC_POINT_BEHIND_ANSWER, w);

        if (ml_write(&fake.volume, data, sizeof(data), BOTH_PLACE, 0, w)
                != (int) sizeof(data)) {
            ret = 3;
        } else if (await_arrival(AFPC_POINT_BEHIND_ANSWER, arrived) != 0) {
            ret = 4;
        } else {
            waits = points_count(&counts[AFPC_POINT_TURN_WAIT]);

            if (start_read(&c, &fake.volume, r, got, sizeof(got), BOTH_PLACE)
                    != 0) {
                ret = 5;
            } else {
                /* The read's drain waits for the turn the act holds. */
                if (await_call_or_arrival(&c, AFPC_POINT_TURN_WAIT, waits)
                        != 0) {
                    ret = 6;
                }

                let_go();

                if (end_call(&c) != 0 || c.result != (int) sizeof(got)
                        || memcmp(got, data, sizeof(got)) != 0) {
                    ret = ret ? ret : 7;
                }
            }
        }
    }

    let_go();

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, r, NULL);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A window opened beside a writer held before its frame: a later read
 *        waits in its drain for the write's held reply and has its bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_window_opened_beside_a_held_reply_reads_the_write(void)
{
    static char first[64U * 1024U];
    struct afp_fake_server fake;
    struct afp_file_info *w;
    struct afp_file_info *r;
    struct case_call writing;
    struct case_call reading;
    char data[SHORT_WRITE];
    char got[SHORT_WRITE];
    unsigned int arrived;
    unsigned int waits;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_both(&fake, "/file", "/file", &w, &r) != 0) {
        return 1;
    }

    fill(data, sizeof(data), BOTH_PLACE, 49);
    arrived = points_count(&counts[AFPC_POINT_BEHIND_HELD]);
    hold_at(AFPC_POINT_BEHIND_HELD, w);

    if (start_write(&writing, &fake.volume, w, data, sizeof(data), BOTH_PLACE,
                    0) != 0) {
        let_go();
        close_forks(&fake.volume, w, r, NULL);
        afp_fake_server_stop(&fake);
        return 2;
    }

    /* The writer holds its turn with no entry: the opening drains nothing. */
    if (await_arrival(AFPC_POINT_BEHIND_HELD, arrived) != 0) {
        ret = 3;
    } else if (ml_read(&fake.volume, first, sizeof(first), 0, r, &eof)
               != (int) sizeof(first) || !r->window
               || settle(fake.server) != 0) {
        ret = 4;
    }

    hold_again(&fake, afpWriteExt);
    let_go();

    if (end_call(&writing) != 0 || writing.result != (int) sizeof(data)) {
        ret = ret ? ret : 5;
    } else if (ret == 0) {
        waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

        if (start_read(&reading, &fake.volume, r, got, sizeof(got),
                       BOTH_PLACE) != 0) {
            ret = 6;
        } else {
            if (await_call_or_arrival(&reading, AFPC_POINT_CALL_WAIT, waits)
                    != 0) {
                ret = 7;
            }

            afp_fake_server_release(&fake);

            if (end_call(&reading) != 0 || reading.result != (int) sizeof(got)
                    || memcmp(got, data, sizeof(got)) != 0) {
                ret = ret ? ret : 8;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, r, NULL);
    afp_fake_server_stop(&fake);
    return ret;
}

/* The change a listing's pages run beside */
#define LISTED_LANDING 0
#define LISTED_CLOSE 1
#define LISTED_SHORTER 2

/*!
 * @brief A listing whose second page waits aside while a file's held bytes
 *        land lists the length from after the change, and asks nothing more
 *
 * @param[in] change  LISTED_LANDING with the fork open, LISTED_CLOSE, or
 *                    LISTED_SHORTER, a shorter write over bytes that landed
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_beside_a_change(int change)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_listing l;
    struct case_call c;
    char data[3 * SHORT_WRITE];
    const size_t end = change == LISTED_SHORTER ? sizeof(data) : SHORT_WRITE;
    const size_t at = end - SHORT_WRITE;
    unsigned int asked = 0;
    int rc;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 2;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 50);

    if (at > 0 && (ml_write(&fake.volume, data, at, 0, 0, fp) != (int) at
                   || settle(fake.server) != 0)) {
        ret = 2;
    }

    refuse_sends(fp);

    if (ret == 0 && (ml_write(&fake.volume, data + at, SHORT_WRITE, (off_t) at,
                              0, fp) != (int) SHORT_WRITE || !fp->behind)) {
        ret = 3;
    } else if (ret == 0) {
        /* The first page, which lists the file, then the second aside */
        fake.hold_skip = 1;
        hold_again(&fake, afpEnumerateExt2);
        asked = afp_fake_server_count(&fake, afpGetFileDirParms);

        if (start_listing(&c, &fake.volume, "/", &l) != 0) {
            ret = 4;
        } else {
            if (afp_fake_server_wait_held(&fake) != 0) {
                ret = 5;
            } else {
                refuse_sends(NULL);

                if (change == LISTED_CLOSE) {
                    rc = ml_close(&fake.volume, fp);
                    fork_record_put(fp);
                    fp = NULL;
                } else if (change == LISTED_SHORTER) {
                    rc = ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, fp)
                         != (int) SHORT_WRITE;
                } else {
                    rc = ml_flush(fp);
                }

                if (rc != 0 || settle(fake.server) != 0) {
                    ret = 6;
                }
            }

            afp_fake_server_release(&fake);

            if (end_call(&c) != 0 || c.result != 0) {
                ret = ret ? ret : 7;
            }
        }
    }

    if (ret == 0 && (l.count != 2 || l.entries[0].cnid != 1001
                     || l.entries[0].size != end)) {
        ret = 8;
    } else if (ret == 0
               && afp_fake_server_count(&fake, afpGetFileDirParms) != asked) {
        ret = 9;
    }

    afp_listing_free(&l);
    refuse_sends(NULL);
    afp_fake_server_release(&fake);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A rename of a writer's file onto the name another writer has open
 *        leaves both writing behind, each file holding its own fork's bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_rename_onto_an_open_name_keeps_both_behind(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct case_call w;
    char data[2][2 * SHORT_WRITE];
    const off_t at[2] = { 0, ELSEWHERE };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.file_params = 1;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data[0], sizeof(data[0]), (uint64_t) at[0], 51);
    fill(data[1], sizeof(data[1]), (uint64_t) at[1], 52);

    if (ml_open(&fake.volume, "/a", O_RDWR, &forks[0]) != 0) {
        forks[0] = NULL;
        ret = 2;
    } else if (ml_open(&fake.volume, "/b", O_RDWR, &forks[1]) != 0) {
        forks[1] = NULL;
        ret = 3;
    } else if (ml_write(&fake.volume, data[0], SHORT_WRITE, at[0], 0, forks[0])
               != (int) SHORT_WRITE
               || ml_write(&fake.volume, data[1], SHORT_WRITE, at[1], 0,
                           forks[1]) != (int) SHORT_WRITE
               || settle(fake.server) != 0) {
        ret = 4;
    } else if (ml_rename(&fake.volume, "/a", "/b") != 0) {
        ret = 5;
    }

    /* Each one's next short write returns while the fake server holds its
     * reply aside: neither gates the other. */
    if (ret == 0) {
        hold_again(&fake, afpWriteExt);
    }

    for (unsigned int i = 0; i < 2 && ret == 0; i++) {
        if (start_write(&w, &fake.volume, forks[i], data[i] + SHORT_WRITE,
                        SHORT_WRITE, at[i] + (off_t) SHORT_WRITE, 0) != 0) {
            ret = 6;
        } else {
            int held = afp_fake_server_wait_held(&fake);
            int ended = end_call(&w);
            afp_fake_server_release_aside(&fake);

            if (ended != 0 && end_call(&w) != 0) {
                return 7;
            }

            if (held != 0 || ended != 0 || w.result != (int) SHORT_WRITE) {
                ret = 7;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(fake.server) != 0
                     || !landed(0, sizeof(data[0]), 51)
                     || !landed(ELSEWHERE, sizeof(data[1]), 52))) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, forks[0], forks[1], NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A stat after a truncation the server refused, having cut the fork
 *        first, shows the cut length
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_after_a_refused_cut_shows_the_cut(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.data_length = 4 * SHORT_WRITE;
    fake.refuse_cuts = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    afp_fake_server_refuse(&fake, afpSetForkParms);

    /* The cache holds the record of the old length. */
    if (ml_getattr(&fake.volume, "/file", &st) != 0
            || st.st_size != (off_t)(4 * SHORT_WRITE)) {
        ret = 2;
    } else if (ml_ftruncate(&fake.volume, fp, SHORT_WRITE) == 0) {
        ret = 3;
    } else if (ml_getattr(&fake.volume, "/file", &st) != 0
               || st.st_size != (off_t) SHORT_WRITE) {
        ret = 4;
    }

    afp_fake_server_refuse(&fake, 0);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief The FPReadExt requests the fake server recorded from an offset on
 *
 * @param[in] fake    the fake server
 * @param[in] offset  the offset
 * @returns the count, or UINT_MAX once its record of commands has filled
 */
static unsigned int asked_from(struct afp_fake_server *fake, uint64_t offset)
{
    unsigned int count = 0;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        uint64_t at;
        memcpy(&at, fake->requests[i] + 4, sizeof(at));
        count += fake->commands[i] == afpReadExt && ntoh64(at) >= offset;
    }

    if (fake->ncommands >= sizeof(fake->commands)) {
        count = UINT_MAX;
    }

    pthread_mutex_unlock(&fake->lock);
    return count;
}

/* The reader's file in the Apple cases: three quanta */
#define APPLE_LENGTH (3U * WRITE_QUANTUM)

/*!
 * @brief On an Apple server, a moved fork's answer with no node ID closes
 *        another file's window with no length: none asks past that file's end
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_unnamed_forks_answer_raises_no_other_window(void)
{
    static char got[64U * 1024U];
    struct afp_fake_server fake;
    struct afp_file_info *w;
    struct afp_file_info *r;
    char data[SHORT_WRITE];
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.cnid_by_name = 1;
    fake.data_length = APPLE_LENGTH;
    reset_points();

    if (start_both(&fake, "/w", "/file", &w, &r) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;
    fill(data, sizeof(data), 0, 53);

    if (ml_read(&fake.volume, got, sizeof(got), 0, r, &eof)
            != (int) sizeof(got) || !r->window || settle(fake.server) != 0
            || asked_from(&fake, APPLE_LENGTH) != 0) {
        ret = 2;
    } else if (ml_exchange(&fake.volume, "/w", "/v") != 0 || w->cnid != 0) {
        ret = 3;
    } else if (ml_write(&fake.volume, data, sizeof(data), 2 * ELSEWHERE, 0, w)
               != (int) sizeof(data) || settle(fake.server) != 0
               || rings_window_open(r->window)) {
        ret = 4;
    } else {
        dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "file", r->cnid);

        if (ml_read(&fake.volume, got, sizeof(got), 0, r, &eof)
                != (int) sizeof(got) || settle(fake.server) != 0
                || asked_from(&fake, APPLE_LENGTH) != 0) {
            ret = 5;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, r, NULL);
    afp_fake_server_stop(&fake);
    return ret;
}

/* Legs of the Apple server's "another writer" gate beside a reader */
#define APPLE_GATED 0
#define APPLE_SPELLINGS 1
#define APPLE_OPENED_FIRST 2
#define APPLE_EXCHANGED 3

/*!
 * @brief On an Apple server, a reader beside a writer of its file opens no
 *        window, and one whose window came first reads the written bytes
 *
 * @param[in] leg  APPLE_GATED, APPLE_SPELLINGS (two spellings), APPLE_EXCHANGED
 *                 (a reader of the moved writer's new name), APPLE_OPENED_FIRST
 * @returns 0, or the number of the step that failed
 */
static int utest_an_apple_reader_beside_a_writer(int leg)
{
    static char got[64U * 1024U];
    struct afp_fake_server fake;
    struct afp_file_info *w;
    struct afp_file_info *r;
    struct stat st;
    char data[SHORT_WRITE];
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.cnid_by_name = 1;
    reset_points();

    if (start_both(&fake, leg == APPLE_OPENED_FIRST ? NULL
                   : leg == APPLE_SPELLINGS ? "/Data" : "/data",
                   leg == APPLE_EXCHANGED ? "/other" : "/data", &w, &r) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;
    fill(data, sizeof(data), BOTH_PLACE, 54);

    /* The moved writer keeps no node ID here, so it shares a file with the
     * reader by its directory alone. */
    if (leg == APPLE_EXCHANGED) {
        ml_close(&fake.volume, r);
        fork_record_put(r);
        r = NULL;

        if (ml_exchange(&fake.volume, "/data", "/b") != 0 || w->cnid != 0) {
            ret = 7;
        } else if (ml_open(&fake.volume, "/B", O_RDONLY, &r) != 0) {
            r = NULL;
            ret = 7;
        } else if (ml_getattr(&fake.volume, "/B", &st) != 0) {
            /* The record is the stamp, as an Apple open tells no length. */
            ret = 7;
        }
    }

    if (ret != 0 || leg != APPLE_OPENED_FIRST) {
        /* As asked: the read's own request, and no window. */
        if (ret == 0 && (ml_read(&fake.volume, got, sizeof(got), 0, r, &eof)
                         != (int) sizeof(got) || r->window)) {
            ret = 2;
        }
    } else if (ml_read(&fake.volume, got, sizeof(got), 0, r, &eof)
               != (int) sizeof(got) || !r->window || settle(fake.server) != 0) {
        ret = 3;
    } else if (ml_open(&fake.volume, "/data", O_RDWR, &w) != 0) {
        w = NULL;
        ret = 4;
    } else if (ml_write(&fake.volume, data, sizeof(data), BOTH_PLACE, 0, w)
               != (int) sizeof(data) || ml_fsync(&fake.volume, w) != 0) {
        ret = 5;
    } else if (ml_read(&fake.volume, got, sizeof(data), BOTH_PLACE, r, &eof)
               != (int) sizeof(data) || memcmp(got, data, sizeof(data)) != 0) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, r, NULL);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief On an Apple server, an opener held while a writer of its file opens
 *        and writes reads the gate set: no window, and the written bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_apple_opener_beside_a_writers_open_reads_the_gate(void)
{
    static char got[64U * 1024U];
    struct afp_fake_server fake;
    struct afp_file_info *w = NULL;
    struct afp_file_info *r;
    struct case_call c;
    char data[SHORT_WRITE];
    unsigned int arrived;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_both(&fake, NULL, "/data", &w, &r) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_MACINTOSH;
    fill(data, sizeof(data), BOTH_PLACE, 56);
    arrived = points_count(&counts[AFPC_POINT_AHEAD_OPEN]);
    hold_at(AFPC_POINT_AHEAD_OPEN, r);

    if (start_read(&c, &fake.volume, r, got, sizeof(got), 0) != 0) {
        let_go();
        close_forks(&fake.volume, r, NULL, NULL);
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (await_arrival(AFPC_POINT_AHEAD_OPEN, arrived) != 0) {
        ret = 3;
    } else if (ml_open(&fake.volume, "/data", O_RDWR, &w) != 0) {
        w = NULL;
        ret = 4;
    } else if (ml_write(&fake.volume, data, sizeof(data), BOTH_PLACE, 0, w)
               != (int) sizeof(data) || settle(fake.server) != 0) {
        ret = 5;
    }

    let_go();

    if (end_call(&c) != 0 || c.result != (int) sizeof(got)) {
        ret = ret ? ret : 6;
    } else if (ret == 0 && r->window) {
        ret = 7;
    } else if (ret == 0 && (ml_fsync(&fake.volume, w) != 0
                            || ml_read(&fake.volume, got, sizeof(data),
                                       BOTH_PLACE, r, &eof)
                            != (int) sizeof(data)
                            || memcmp(got, data, sizeof(data)) != 0)) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, r, NULL);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A resource fork's write, read and truncation through the mid level
 *        take no fork's turn
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_resource_forks_calls_take_no_turn(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *rp = NULL;
    char data[SHORT_WRITE];
    unsigned int takes;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.file_params = 1;
    fake.read_file = 1;
    fake.resource_length = SHORT_WRITE;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fill(data, sizeof(data), 0, 57);

    if (ml_open(&fake.volume, "/.AppleDouble/file", O_RDWR, &rp) != 0) {
        rp = NULL;
        ret = 2;
    } else {
        takes = points_count(&counts[AFPC_POINT_TURN_TAKE]);

        if (ml_write(&fake.volume, data, sizeof(data), 0, 0, rp)
                != (int) sizeof(data)
                || ml_read(&fake.volume, data, sizeof(data), 0, rp, &eof) < 0
                || ml_ftruncate(&fake.volume, rp, SHORT_WRITE / 2) != 0) {
            ret = 3;
        } else if (points_count(&counts[AFPC_POINT_TURN_TAKE]) != takes) {
            ret = 4;
        }
    }

    close_forks(&fake.volume, rp, NULL, NULL);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief Held runs share the spare list's cap with the places: a run's
 *        quantum goes back to the list, and the next run takes it
 *
 * @param[in] readahead  the mount's readahead, the list's cap, or 0, which
 *                       keeps one spare
 * @returns 0, or the number of the step that failed
 */
static int utest_held_runs_share_the_spares_cap(unsigned int readahead)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    char data[4 * SHORT_WRITE];
    unsigned int mapped;
    unsigned int unmapped;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(file_bytes, 0, sizeof(file_bytes));
    fake.written = file_bytes;
    fake.written_room = sizeof(file_bytes);
    reset_points();

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = WRITE_QUANTUM;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fill(data, sizeof(data), 0, 55);

    if (ml_start_deferred_sender(&fake.volume, readahead, 4, 1) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &fp) != 0) {
        fp = NULL;
        ret = 2;
    }

    mapped = __atomic_load_n(&maps, __ATOMIC_RELAXED);
    unmapped = __atomic_load_n(&unmaps, __ATOMIC_RELAXED);

    /* Two rounds, each a write on its way and a short write held behind */
    for (unsigned int i = 0; i < 2 && ret == 0; i++) {
        const unsigned int at = 2 * i * SHORT_WRITE;
        hold_again(&fake, afpWriteExt);

        if (ml_write(&fake.volume, data + at, SHORT_WRITE, at, 0, fp)
                != (int) SHORT_WRITE
                || ml_write(&fake.volume, data + at + SHORT_WRITE, SHORT_WRITE,
                            at + SHORT_WRITE, 0, fp) != (int) SHORT_WRITE
                || !fp->behind || fp->behind->len != SHORT_WRITE) {
            ret = 3;
        }

        afp_fake_server_release(&fake);

        if (ret == 0 && (settle(fake.server) != 0 || fp->behind)) {
            ret = 4;
        }
    }

    if (ret == 0
            && (__atomic_load_n(&maps, __ATOMIC_RELAXED) - mapped != 1U
                || __atomic_load_n(&unmaps, __ATOMIC_RELAXED) - unmapped
                != 0U)) {
        ret = 5;
    } else if (ret == 0 && !landed(0, sizeof(data), 55)) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief Two forks' held runs at once map two quanta, and the one given back
 *        past the cap of a mount that reads nothing ahead is unmapped
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_held_quantum_past_the_cap_is_unmapped(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *forks[2] = { NULL, NULL };
    char data[4 * SHORT_WRITE];
    unsigned int mapped;
    unsigned int unmapped;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* Two files of their own, so no writer's gate drains the other */
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();
    fill(data, sizeof(data), 0, 56);

    if (start_writing(&fake, 4, &forks[0]) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/other", O_RDWR, &forks[1]) != 0) {
        forks[1] = NULL;
        ret = 2;
    }

    mapped = __atomic_load_n(&maps, __ATOMIC_RELAXED);
    unmapped = __atomic_load_n(&unmaps, __ATOMIC_RELAXED);
    /* The server holds the first write: each fork's second is held behind. */
    hold_again(&fake, afpWriteExt);

    for (unsigned int i = 0; i < 2 && ret == 0; i++) {
        const unsigned int at = 2 * i * SHORT_WRITE;

        if (ml_write(&fake.volume, data + at, SHORT_WRITE, at, 0, forks[i])
                != (int) SHORT_WRITE
                || ml_write(&fake.volume, data + at + SHORT_WRITE, SHORT_WRITE,
                            at + SHORT_WRITE, 0, forks[i]) != (int) SHORT_WRITE
                || !forks[i]->behind || forks[i]->behind->len != SHORT_WRITE) {
            ret = 3;
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 4;
    } else if (ret == 0
               && (__atomic_load_n(&maps, __ATOMIC_RELAXED) - mapped != 2U
                   || __atomic_load_n(&unmaps, __ATOMIC_RELAXED) - unmapped
                   != 1U)) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, forks[1], NULL, NULL);
    stop_writing(&fake, forks[0]);
    return ret;
}

/*!
 * @brief The spare quanta a server's list holds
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
 * @brief A held run taken while a closed window's give-up waits for a reply's
 *        pass maps a quantum of its own: the writer's bytes land whole
 *
 * The pass, held after its take, fills the place's quantum once let go.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_held_run_takes_no_quantum_a_give_up_holds(void)
{
    static char got[64U * 1024U];
    struct afp_fake_server fake;
    struct afp_file_info *w;
    struct afp_file_info *r;
    struct case_call c;
    char data[2 * SHORT_WRITE];
    unsigned int arrived;
    unsigned int waits;
    unsigned int spares;
    int eof;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.cnid_by_name = 1;
    reset_points();

    if (start_both(&fake, "/w", "/file", &w, &r) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 58);

    /* The second read's slide gives the quantum the place after it takes,
     * so the list holds what it held before that read. */
    if (ml_read(&fake.volume, got, sizeof(got), 0, r, &eof)
            != (int) sizeof(got) || settle(fake.server) != 0) {
        ret = 2;
    } else {
        spares = spares_held(fake.server);
        arrived = points_count(&counts[AFPC_POINT_READ_PASS]);
        /* Before the close starts: its give-up may wait at once. */
        waits = points_count(&counts[AFPC_POINT_PASS_WAIT]);
        hold_at(AFPC_POINT_READ_PASS, fake.server);

        /* The deferred sender's ask ends before the close, whose give-up then
         * meets the held place first and waits before it gives a quantum. */
        if (ml_read(&fake.volume, got, WRITE_QUANTUM, 2 * WRITE_QUANTUM, r,
                    &eof) != (int) WRITE_QUANTUM
                || await_arrival(AFPC_POINT_READ_PASS, arrived) != 0
                || await_port(fake.server) != 0) {
            ret = 3;
        } else if (start_call(&c, CASE_CLOSE, &fake.volume, r, NULL, NULL)
                   != 0) {
            ret = 4;
        } else {
            /* The writer's first write waits unread behind the held pass. */
            if (await_arrival(AFPC_POINT_PASS_WAIT, waits) != 0
                    || spares_held(fake.server) != spares
                    || ml_write(&fake.volume, data, SHORT_WRITE, 0, 0, w)
                    != (int) SHORT_WRITE
                    || ml_write(&fake.volume, data + SHORT_WRITE, SHORT_WRITE,
                                SHORT_WRITE, 0, w) != (int) SHORT_WRITE
                    || !w->behind || w->behind->len != SHORT_WRITE) {
                ret = 5;
            }

            let_go();

            if (end_call(&c) != 0) {
                return ret ? ret : 6;
            }

            fork_record_put(r);
            r = NULL;
        }
    }

    let_go();

    if (ret == 0 && (settle(fake.server) != 0
                     || !landed(0, sizeof(data), 58))) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, w, r, NULL);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read-only fork's FLUSH, which libfuse 2 sends at every close,
 *        answers 0 and takes no fork's turn
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_only_forks_flush_takes_no_turn(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *reader = NULL;
    unsigned int takes;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/other", O_RDONLY, &reader) != 0) {
        reader = NULL;
        ret = 2;
    } else {
        takes = points_count(&counts[AFPC_POINT_TURN_TAKE]);

        if (reader->writes_behind || ml_flush(reader) != 0
                || points_count(&counts[AFPC_POINT_TURN_TAKE]) != takes) {
            ret = 3;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, reader, NULL, NULL);
    stop_writing(&fake, fp);
    return ret;
}

/* A call's lookups as the cache counts them */
#define COUNTED_STAT 0      /* a stat the cache cannot answer, then one it can */
#define COUNTED_BESIDE 1    /* a stat the cache answers beside held bytes */
#define COUNTED_FINDER 2    /* a Finder info read the cache cannot answer */

/*!
 * @brief A call counts its path's lookups in the cache's counters once,
 *        whether the cache answers it or the server
 *
 * @param[in] leg  COUNTED_STAT, COUNTED_BESIDE or COUNTED_FINDER
 * @returns 0, or the number of the step that failed
 */
static int utest_a_call_counts_its_lookups_once(int leg)
{
    struct afp_fake_server fake;
    struct dir_cache_counts before;
    struct dir_cache_counts after;
    struct afp_file_info *fp;
    struct stat st;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 17);

    if (leg == COUNTED_BESIDE) {
        refuse_sends(fp);

        if (ml_getattr(&fake.volume, "/s", &st) != 0
                || ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                != (int) sizeof(data)) {
            ret = 2;
        }
    }

    dir_cache_counts(&fake.volume, &before);

    /* The fake server's Finder info is all zero. */
    if (ret == 0 && (leg == COUNTED_FINDER
                     ? ml_getfinderinfo(&fake.volume, "/s", NULL, 0)
                     != -ENOATTR
                     : ml_getattr(&fake.volume, "/s", &st) != 0)) {
        ret = 3;
    }

    dir_cache_counts(&fake.volume, &after);

    if (ret == 0 && (leg == COUNTED_BESIDE
                     ? after.hits != before.hits + 1
                     || after.stat_hits != before.stat_hits + 1
                     || after.misses != before.misses
                     : after.misses != before.misses + 1
                     || after.hits != before.hits)) {
        ret = 4;
    } else if (ret == 0 && leg == COUNTED_STAT) {
        before = after;

        if (ml_getattr(&fake.volume, "/s", &st) != 0) {
            ret = 5;
        }

        dir_cache_counts(&fake.volume, &after);

        if (ret == 0 && (after.hits != before.hits + 1
                         || after.stat_hits != before.stat_hits + 1
                         || after.misses != before.misses)) {
            ret = 6;
        }
    }

    refuse_sends(NULL);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief The FPWriteExt requests the client has written
 *
 * @param[in] server  the session's server
 * @returns the count, which moves in the call that sends the request
 */
static uint64_t written_out(struct afp_server *server)
{
    uint64_t count;
    pthread_mutex_lock(&server->send_mutex);
    count = server->stats.commands[afpWriteExt];
    pthread_mutex_unlock(&server->send_mutex);
    return count;
}

/*!
 * @brief The times the case's log holds a text
 *
 * @param[in] text  the text
 * @returns the count
 */
static unsigned int logged_times(const char *text)
{
    unsigned int times = 0;
    pthread_mutex_lock(&points_lock);

    for (const char *at = strstr(logged, text); at;
            at = strstr(at + 1, text)) {
        times++;
    }

    pthread_mutex_unlock(&points_lock);
    return times;
}

/*!
 * @brief A refused write fails its fork's flush, writes and close, logged
 *        once, and the flush still syncs what landed
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_failure_stays_with_the_fork(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[WRITE_QUANTUM];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    reset_points();

    if (start_writing(&fake, 1, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 60);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 2;
    } else if (ml_fsync(&fake.volume, fp) != -ENOSPC) {
        ret = 3;
    } else if (settle(fake.server) != 0
               || afp_fake_server_count(&fake, afpSyncFork) != 1) {
        ret = 4;
    } else if (ml_write(&fake.volume, data, 100, WRITE_QUANTUM, 0, fp)
               != -ENOSPC || afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 5;
    } else if (ml_close(&fake.volume, fp) != -ENOSPC) {
        ret = 6;
    } else if (logged_times("File 'file': ") != 1) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write behind that the server takes short with no error, as on a
 *        volume that fills inside it, fails its fork's flush, writes and
 *        close with ENOSPC
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_short_answer_fails_the_fork_as_full(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.write_short = SHORT_WRITE / 2;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 61);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 2;
    } else if (ml_fsync(&fake.volume, fp) != -ENOSPC) {
        ret = 3;
    } else if (ml_write(&fake.volume, data, 100, SHORT_WRITE, 0, fp)
               != -ENOSPC || afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 4;
    } else if (ml_close(&fake.volume, fp) != -ENOSPC) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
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
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[100];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 61);
    forget_open_forks(&fake.volume);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp) != -EIO) {
        ret = 2;
    } else if (settle(fake.server) != 0
               || afp_fake_server_count(&fake, afpWriteExt) != 0) {
        ret = 3;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A failed fork a new session left without its number answers its
 *        failure at its next write, flush and close
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_forgotten_fork_keeps_its_failure(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[WRITE_QUANTUM];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    reset_points();

    if (start_writing(&fake, 1, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 59);

    /* The deferred sender takes the refusal before the new session's forget. */
    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || settle(fake.server) != 0
            || __atomic_load_n(&fp->failure, __ATOMIC_ACQUIRE) != ENOSPC) {
        ret = 2;
    } else {
        forget_open_forks(&fake.volume);

        if (ml_write(&fake.volume, data, 100, WRITE_QUANTUM, 0, fp)
                != -ENOSPC) {
            ret = 3;
        } else if (ml_fsync(&fake.volume, fp) != -ENOSPC) {
            ret = 4;
        } else if (ml_close(&fake.volume, fp) != -ENOSPC
                   || afp_fake_server_count(&fake, afpWriteExt) != 1) {
            ret = 5;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A fork that failed holds no request of its file back: a change by
 *        path goes, its flush and close answer the refusal
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_fork_holds_no_request_back(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct utimbuf times = { 1700000000, 1700000000 };
    char data[WRITE_QUANTUM];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 62);

    /* The second write's bytes are held behind the first, then let go. */
    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || afp_fake_server_wait_held(&fake) != 0
            || ml_write(&fake.volume, data, 100, WRITE_QUANTUM, 0, fp)
            != 100) {
        ret = 2;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && settle(fake.server) != 0) {
        ret = 3;
    } else if (ret == 0 && ml_utime(&fake.volume, "/file", &times) != 0) {
        ret = 4;
    } else if (ret == 0 && ml_fsync(&fake.volume, fp) != -ENOSPC) {
        ret = 5;
    } else if (ret == 0 && (ml_close(&fake.volume, fp) != -ENOSPC
                            || settle(fake.server) != 0
                            || afp_fake_server_count(&fake, afpWriteExt)
                            != 1)) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Short writes join into a larger quantum, whole ones leave as they
 *        came, the first's answer held aside
 *
 * @param[in] whole  1 for writes of a mebibyte, the most Linux hands a mount
 *                   in one call, 0 for writes of half of one
 * @returns 0, or the number of the step that failed
 */
static int utest_writes_under_a_larger_quantum(int whole)
{
    static char data[1048576];
    /* A mebibyte and seven pages, as Netatalk grows one for its link */
    const uint64_t quantum = 1077248;
    const size_t each = whole ? sizeof(data) : sizeof(data) / 2;
    const unsigned int writes = whole ? 2 : 4;
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    uint64_t len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.max_request = (uint32_t) quantum + 64;
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.server->quantum = (uint32_t) quantum;

    for (unsigned int i = 0; ret == 0 && i < writes; i++) {
        if (ml_write(&fake.volume, data, each, (off_t)(i * each), 0, fp)
                != (int) each
                || (i == 0 && afp_fake_server_wait_held(&fake) != 0)) {
            ret = 2;
        }
    }

    /* The second request is the next mebibyte as it came, or the quantum
     * that three writes filled behind the first. */
    if (ret == 0 && settle(fake.server) != 0) {
        ret = 3;
    } else if (ret == 0 && (written_at(&fake, 0, &len) != 0 || len != each)) {
        ret = 4;
    } else if (ret == 0 && (written_at(&fake, 1, &len) != each
                            || len != (whole ? each : quantum))) {
        ret = 5;
    }

    afp_fake_server_release(&fake);

    /* The close sends the rest past the quantum; whole writes left none. */
    if (ret == 0 && (ml_close(&fake.volume, fp) != 0
                     || settle(fake.server) != 0
                     || afp_fake_server_count(&fake, afpWriteExt)
                     != (whole ? 2U : 3U))) {
        ret = 6;
    } else if (ret == 0 && !whole
               && written_at(&fake, 2, &len) != each + quantum) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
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
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char data[100];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    reset_points();

    if (afp_fake_server_listen(&fake) != 0) {
        return 1;
    } else if ((server = afp_fake_server_mount(&fake, 0, 4, 1, "/file",
                                               &volume, &fp)) == NULL) {
        afp_fake_server_stop_listening(&fake);
        return 1;
    }

    /* The mark is the open's: the file opens again, sending no locks. */
    fill(data, sizeof(data), 0, 63);
    ml_close(volume, fp);
    fork_record_put(fp);
    volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;

    if (ml_open(volume, "/file", O_RDWR, &fp) != 0) {
        afp_server_remove(server);
        afp_fake_server_stop_listening(&fake);
        return 1;
    }

    if (!fp->writes_behind
            || ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || ml_fsync(volume, fp) != -ENOSPC) {
        ret = 2;
    } else if (afp_server_suspend(server) != 0
               || !afp_server_is_suspended(server)) {
        ret = 3;
    } else if (afp_fake_server_count(&fake, afpZzzzz) != 1
               || afp_fake_server_count(&fake, afpWriteExt) != 1) {
        ret = 4;
    }

    if (ret != 0) {
        give_up_points();
    }

    /* The close fails on the session that sleeps. */
    ml_close(volume, fp);
    fork_record_put(fp);
    afp_server_remove(server);
    afp_fake_server_stop_listening(&fake);
    return ret;
}

/*!
 * @brief No fork's bytes wait for another fork's reply: three files' writes
 *        each leave at once while the first's answer is held
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_held_bytes_wait_for_no_other_reply(void)
{
    static const char *const paths[] = { "/a", "/b", "/c" };
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *forks[3] = { NULL, NULL, NULL };
    struct case_call w[3];
    char data[10];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* Three files, each with a node ID, so no open gates another's writer */
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 64);

    for (int i = 0; ret == 0 && i < 3; i++) {
        if (ml_open(&fake.volume, paths[i], O_RDWR, &forks[i]) != 0) {
            forks[i] = NULL;
            ret = 2;
        }
    }

    for (int i = 0; ret == 0 && i < 3; i++) {
        if (start_write(&w[i], &fake.volume, forks[i], data, sizeof(data), 0, 0)
                != 0) {
            ret = 3;
        } else if (end_call(&w[i]) != 0) {
            ret = 10 + i;
        } else if (w[i].result != (int) sizeof(data)
                   || written_out(fake.server) != (uint64_t) i + 1) {
            ret = 20 + i;
        }
    }

    if (ret == 0 && afp_fake_server_wait_held(&fake) != 0) {
        ret = 6;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(fake.server) != 0
                     || afp_fake_server_count(&fake, afpWriteExt) != 3)) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, forks[0], forks[1], forks[2]);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A fork with no write on its way sends bytes short of a quantum at
 *        once, and their answer, taken with no call, raises no listing after
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_bytes_leave_at_once_with_none_on_their_way(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_listing l;
    struct case_call w;
    char data[100];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 65);

    if (start_write(&w, &fake.volume, fp, data, sizeof(data), 0, 0) != 0) {
        ret = 2;
    } else if (afp_fake_server_wait_held(&fake) != 0 || end_call(&w) != 0
               || w.result != (int) sizeof(data)) {
        /* It left in its own call and returned while its answer is held. */
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(fake.server) != 0 || fp->behind
                     || fake.data_length != sizeof(data))) {
        ret = 4;
    } else if (ret == 0) {
        /* Another client cuts the file once the server has the write. */
        fake.data_length = 10;

        if (ml_readdir(&fake.volume, "/", &l) != 0 || l.count != 1
                || l.entries[0].size != 10) {
            ret = 5;
        }
    }

    afp_listing_free(&l);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/* The quanta utest_the_most_writes_are_kept_on_their_way() writes in one call,
 * and its quantum, so that they fit the fake server's file */
#define MOST_QUANTA (AFP_WRITEBEHIND_MAX + 6U)
#define MOST_QUANTUM 4096U

/*!
 * @brief A volume set to the most writes keeps that many on their way, the
 *        first's answer held aside, and every byte lands
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_most_writes_are_kept_on_their_way(void)
{
    static char data[MOST_QUANTA * MOST_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, AFP_WRITEBEHIND_MAX, &fp) != 0) {
        return 1;
    }

    fake.server->quantum = MOST_QUANTUM;
    fill(data, sizeof(data), 0, 66);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    /* The writer's first wait is for its oldest write, the one aside. */
    if (start_write(&w, &fake.volume, fp, data, sizeof(data), 0, 0) != 0) {
        ret = 2;
    } else if (afp_fake_server_wait_held(&fake) != 0
               || await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
        ret = 3;
    } else if (written_out(fake.server) != AFP_WRITEBEHIND_MAX) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (ret != 2 && end_call(&w) != 0 && ret == 0) {
        ret = 5;
    } else if (ret == 0 && (w.result != (int) sizeof(data)
                            || ml_close(&fake.volume, fp) != 0)) {
        ret = 6;
    } else if (ret == 0 && (fake.data_length != sizeof(data)
                            || !landed(0, sizeof(data), 66))) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/* utest_a_write_without_room_waits()'s quantum: the second write waits in the
 * socketpair while the fake server holds the first, and macOS's and the BSDs'
 * hold 8 KiB */
#define ROOM_QUANTUM 2048U

/*!
 * @brief A write past its fork's writes on their way, or over bytes on their
 *        way, waits for a reply, the first held
 *
 * @param[in] overlap  1 for a third write over the first's bytes, 0 for a
 *                     third past two writes on their way
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_without_room_waits(int overlap)
{
    static char data[4 * ROOM_QUANTUM];
    const off_t at[4] = { 0, overlap ? 2 * ROOM_QUANTUM : ROOM_QUANTUM,
                          overlap ? 0 : 2 * ROOM_QUANTUM, 3 * ROOM_QUANTUM
                        };
    const unsigned int writes = overlap ? 3 : 4;
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w[4];
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, overlap ? 4 : 2, &fp) != 0) {
        return 1;
    }

    fake.server->quantum = ROOM_QUANTUM;
    fill(data, sizeof(data), 0, 67);

    for (unsigned int i = 0; ret == 0 && i < 2; i++) {
        if (start_write(&w[i], &fake.volume, fp, data + at[i], ROOM_QUANTUM,
                        at[i], 0) != 0 || end_call(&w[i]) != 0
                || w[i].result != (int) ROOM_QUANTUM) {
            ret = 2;
        }
    }

    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ret == 0 && (afp_fake_server_wait_held(&fake) != 0
                     || start_write(&w[2], &fake.volume, fp, data + at[2],
                                    ROOM_QUANTUM, at[2], 0) != 0)) {
        ret = 3;
    } else if (ret == 0 && (await_call_or_arrival(&w[2], AFPC_POINT_CALL_WAIT,
                                                  waits) != 0
                            || points_count(&w[2].done) != 0
                            || written_out(fake.server) != 2)) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (ret != 2 && ret != 3 && end_call(&w[2]) != 0 && ret == 0) {
        ret = 5;
    } else if (ret == 0 && w[2].result != (int) ROOM_QUANTUM) {
        ret = 6;
    } else if (ret == 0 && !overlap
               && ml_write(&fake.volume, data + at[3], ROOM_QUANTUM, at[3], 0,
                           fp) != (int) ROOM_QUANTUM) {
        ret = 7;
    } else if (ret == 0 && (ml_close(&fake.volume, fp) != 0
                            || afp_fake_server_count(&fake, afpWriteExt)
                            != writes
                            || !landed(0, ROOM_QUANTUM, 67)
                            || !landed(at[1], ROOM_QUANTUM, 67)
                            || (!overlap && !landed(0, sizeof(data), 67)))) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Bytes short of a quantum wait for every write of their fork on its
 *        way, then leave at the last reply with no further call
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_held_bytes_wait_for_every_write_on_its_way(void)
{
    static char data[2 * WRITE_QUANTUM + 100];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.hold_skip = 1;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 68);

    /* The first quantum is answered, the second set aside. */
    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else if (settle(fake.server) != 0 || written_out(fake.server) != 2) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(fake.server) != 0
                     || afp_fake_server_count(&fake, afpWriteExt) != 3
                     || fake.data_length != sizeof(data)
                     || !landed(0, sizeof(data), 68))) {
        ret = 4;
    } else if (ret == 0 && ml_close(&fake.volume, fp) != 0) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The deferred sender takes a reply with no call of the case's, and a
 *        writer beside a write whose answer is aside waits for none
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_tender_waits_for_no_reply(void)
{
    static char data[3 * WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.hold_skip = 1;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 69);

    /* The first answer's post gives the entry back once taken. */
    if (ml_write(&fake.volume, data, WRITE_QUANTUM, 0, 0, fp)
            != (int) WRITE_QUANTUM || settle(fake.server) != 0 || fp->behind) {
        ret = 2;
    } else if (ml_write(&fake.volume, data + WRITE_QUANTUM, WRITE_QUANTUM,
                        WRITE_QUANTUM, 0, fp) != (int) WRITE_QUANTUM
               || afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ret == 0 && start_write(&w, &fake.volume, fp, data + 2 * WRITE_QUANTUM,
                                WRITE_QUANTUM, 2 * WRITE_QUANTUM, 0) != 0) {
        ret = 4;
    } else if (ret == 0 && (await_call_or_arrival(&w, AFPC_POINT_CALL_WAIT,
                                                  waits) != 0
                            || points_count(&w.done) == 0)) {
        ret = 5;
    }

    afp_fake_server_release(&fake);

    if (ret != 2 && ret != 3 && ret != 4 && end_call(&w) != 0 && ret == 0) {
        ret = 6;
    } else if (ret == 0 && (w.result != (int) WRITE_QUANTUM
                            || settle(fake.server) != 0
                            || afp_fake_server_count(&fake, afpWriteExt) != 3
                            || !landed(0, sizeof(data), 69))) {
        ret = 7;
    } else if (ret == 0 && ml_close(&fake.volume, fp) != 0) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Held bytes land before a request that reads or changes their file
 *
 * @param[in] what  the request's command; afpSetFileParms for a Finder
 *                  information write, afpSetFileDirParms for utime(2)
 * @returns 0, or the number of the step that failed
 */
static int utest_held_bytes_land_first(uint8_t what)
{
    static char data[100];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *info = NULL;
    struct utimbuf times = { 1700000000, 1700000000 };
    struct stat st;
    char got[32];
    unsigned int wrote;
    unsigned int then;
    unsigned int looked;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.read_file = 1;
    fake.data_length = 4096;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fill(data, sizeof(data), 0, 70);

    /* The stat's record, which the drain's answer then forgets */
    if (what == afpGetFileDirParms
            && ml_getattr(&fake.volume, "/file", &st) != 0) {
        ret = 2;
    }

    refuse_sends(fp);

    if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                     != (int) sizeof(data) || written_out(fake.server) != 0)) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && what == afpSetFileDirParms
            && ml_utime(&fake.volume, "/file", &times) != 0) {
        ret = 3;
    } else if (ret == 0 && what == afpSetFileParms
               && (ml_open(&fake.volume, "/.AppleDouble/file.finderinfo",
                           O_WRONLY, &info) != 0
                   || ml_write(&fake.volume, data, 32, 0, 0, info) != 32)) {
        ret = 3;
    } else if (ret == 0 && what == afpReadExt
               && (ml_open(&fake.volume, "/file", O_RDONLY, &info) != 0
                   || ml_read(&fake.volume, got, sizeof(got), 0, info, &eof)
                   != (int) sizeof(got))) {
        ret = 3;
    } else if (ret == 0 && what == afpSetForkParms
               && ml_open(&fake.volume, "/file", O_WRONLY | O_TRUNC, &info)
               != 0) {
        ret = 3;
    } else if (ret == 0 && what == afpGetFileDirParms
               && ml_getattr(&fake.volume, "/file", &st) != 0) {
        ret = 3;
    } else if (ret == 0 && what == afpMoveAndRename) {
        /* The new name is free: the server knows no object at it. */
        fake.refusal = kFPObjectNotFound;
        afp_fake_server_refuse(&fake, afpGetFileDirParms);
        (void) ml_rename(&fake.volume, "/file", "/g");
        afp_fake_server_refuse(&fake, 0);
    } else if (ret == 0 && what == afpExchangeFiles) {
        (void) ml_exchange(&fake.volume, "/file", "/g");
    }

    wrote = recorded(&fake, afpWriteExt, 0);
    looked = recorded(&fake, afpGetFileDirParms,
                      afp_fake_server_count(&fake, afpGetFileDirParms) - 1);
    then = what == afpGetFileDirParms ? looked
           : recorded(&fake, what == afpSetFileParms ? afpSetFileDirParms
                      : what, 0);

    /* The Finder information's set carries the time its read found, which
     * the write would undo were it to land between them. */
    if (ret == 0 && (wrote == UINT_MAX || then == UINT_MAX || wrote > then)) {
        ret = 4;
    } else if (ret == 0 && what == afpSetFileParms
               && (looked < wrote || looked > then)) {
        ret = 5;
    } else if (ret == 0 && ((info && ml_close(&fake.volume, info) != 0)
                            || ml_close(&fake.volume, fp) != 0
                            || !landed(0, sizeof(data), 70))) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(info);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The last bytes of each burst of writes reach the server with no
 *        further call
 *
 * @param[in] bursts  how many bursts: the shorter their calls, the more it
 *                    takes to meet a reply at every point of a call
 * @param[in] later   the writes that follow a burst's first 10 bytes
 * @param[in] size    the size of each: with a mebibyte to copy, most bursts'
 *                    first reply comes while that call copies
 * @returns 0, or the number of the step that failed
 */
static int utest_a_bursts_last_bytes_leave_with_no_call(unsigned int bursts,
                                                        unsigned int later,
                                                        size_t size)
{
    static const char data[1048576 - 4096];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    uint64_t length = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.max_request = 1048576 + 64;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.server->quantum = 1048576;

    for (unsigned int burst = 0; ret == 0 && burst < bursts; burst++) {
        if (ml_write(&fake.volume, data, 10, (off_t) length, 0, fp) != 10) {
            ret = 2;
        }

        length += 10;

        for (unsigned int i = 0; ret == 0 && i < later; i++) {
            if (ml_write(&fake.volume, data, size, (off_t) length, 0, fp)
                    != (int) size) {
                ret = 2;
            }

            length += size;
        }

        if (ret == 0 && (settle(fake.server) != 0
                         || fake.data_length != length)) {
            ret = 3;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A writer that waits for a reply holds no other fork's bytes: the set
 *        its own reconnect's end queues sends them past its turn
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_waiting_writer_holds_no_other_fork(void)
{
    static char data[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other = NULL;
    struct case_call w;
    char others[10];
    unsigned int waits;
    int writing = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 80);
    fill(others, sizeof(others), ELSEWHERE, 80);

    if (ml_open(volume, "/other", O_RDWR, &other) != 0) {
        other = NULL;
        ret = 2;
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 1;
    pthread_mutex_unlock(&points_lock);

    if (ret == 0 && (ml_write(volume, data, 10, 0, 0, fp) != 10
                     || ml_write(volume, others, sizeof(others), ELSEWHERE, 0,
                                 other) != (int) sizeof(others))) {
        ret = 3;
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 0;
    pthread_mutex_unlock(&points_lock);
    hold_acts(1);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    /* The writer's held run reconnects; its whole piece over that run then
     * waits for the run's reply under its turn. */
    if (ret == 0 && drop_live_session(&fake) != 0) {
        ret = 4;
    } else if (ret == 0 && start_write(&w, volume, fp, data, sizeof(data), 0,
                                       0) != 0) {
        ret = 5;
    } else if (ret == 0) {
        writing = 1;

        if (afp_fake_server_wait_held(&fake) != 0
                || await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0
                || afp_fake_server_count(&fake, afpWriteExt) != 1) {
            ret = 6;
        }

        hold_acts(0);

        if (ret == 0 && (settle(server) != 0
                         || afp_fake_server_count(&fake, afpWriteExt) != 2
                         || points_count(&w.done) != 0)) {
            ret = 7;
        }
    }

    hold_acts(0);
    afp_fake_server_release(&fake);

    if (writing && (end_call(&w) != 0 || w.result != (int) sizeof(data))) {
        ret = ret ? ret : 8;
    } else if (ret == 0 && (settle(server) != 0
                            || !landed(0, sizeof(data), 80)
                            || !landed(ELSEWHERE, sizeof(others), 80))) {
        ret = 9;
    }

    if (other) {
        ml_close(volume, other);
        fork_record_put(other);
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief Bytes held through a reconnect leave once it ends connected, with
 *        no call
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_held_bytes_outlast_a_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    char data[200];
    unsigned int len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 81);
    refuse_sends(fp);

    if (ml_write(volume, data, 100, 0, 0, fp) != 100) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && drop_live_session(&fake) != 0) {
        ret = 3;
    } else if (ret == 0 && afp_server_reconnect(server, mesg, &len,
                                                sizeof(mesg)) != 0) {
        ret = 4;
    } else if (ret == 0 && (settle(server) != 0
                            || afp_fake_server_count(&fake, afpWriteExt) != 1
                            || !landed(0, 100, 81) || fp->behind)) {
        ret = 5;
    } else if (ret == 0 && (ml_write(volume, data + 100, 100, 100, 0, fp) != 100
                            || ml_fsync(volume, fp) != 0
                            || !landed(0, sizeof(data), 81))) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A suspend beside one whose FPZzzzz the server holds fails at once,
 *        sends nothing and leaves the mark the first's; a resume fails too
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_suspend_beside_another_fails_at_once(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call first;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpZzzzz;
    fake.hold_aside = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    if (start_call(&first, CASE_SUSPEND, volume, NULL, NULL, NULL) != 0) {
        ret = 2;
    } else {
        if (afp_fake_server_wait_held(&fake) != 0) {
            ret = 3;
        } else if (afp_server_suspend(server) != -1
                   || afpc_dsi_ending_name(server) != DSI_ENDING_SUSPEND) {
            ret = 4;
        } else if (afp_server_resume(server, mesg, &len, sizeof(mesg)) != -1) {
            ret = 5;
        }

        afp_fake_server_release(&fake);

        if (end_call(&first) != 0 || first.result != 0
                || !afp_server_is_suspended(server)) {
            ret = ret ? ret : 6;
        } else if (ret == 0 && afp_fake_server_count(&fake, afpZzzzz) != 1) {
            ret = 7;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A suspend waits for a write under way: its drain takes the writer's
 *        turn, and FPZzzzz follows the write's last request
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_suspend_waits_for_a_write_under_way(void)
{
    static char data[5 * WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call w;
    struct case_call s;
    unsigned int waits;
    unsigned int turns;
    unsigned int last;
    unsigned int slept;
    int suspending = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 82);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    /* Four writes on their way, the first aside: the fifth waits for it. */
    if (start_write(&w, volume, fp, data, sizeof(data), 0, 0) != 0) {
        unmount_writing(&fake, server, volume, fp);
        return 2;
    }

    turns = points_count(&counts[AFPC_POINT_TURN_WAIT]);

    if (afp_fake_server_wait_held(&fake) != 0
            || await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
        ret = 3;
    } else if (start_call(&s, CASE_SUSPEND, volume, NULL, NULL, NULL) != 0) {
        ret = 4;
    } else {
        suspending = 1;

        if (await_call_or_arrival(&s, AFPC_POINT_TURN_WAIT, turns) != 0
                || points_count(&s.done) != 0) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);

    if (end_call(&w) != 0 || (suspending && end_call(&s) != 0)) {
        ret = ret ? ret : 6;
    } else if (ret == 0 && (w.result != (int) sizeof(data) || s.result != 0)) {
        ret = 7;
    } else if (ret == 0 && ((last = recorded(&fake, afpWriteExt, 4)) == UINT_MAX
                            || (slept = recorded(&fake, afpZzzzz, 0))
                            == UINT_MAX || slept < last
                            || !landed(0, sizeof(data), 82))) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief An exit waits for a detach under way, whose free waits for a write
 *        on its way, then answers with nothing held
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_exit_waits_for_a_detach_under_way(void)
{
    static char data[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call d;
    struct case_call x;
    unsigned int waits;
    unsigned int unmounts;
    unsigned int closes;
    int exiting = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 83);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);
    closes = afp_fake_server_count(&fake, afpCloseFork);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    }

    /* The last volume's detach removes the server the case still reads. */
    afp_server_hold(server);

    if (ret != 0
            || start_call(&d, CASE_DETACH, volume, NULL, NULL, NULL) != 0) {
        afp_fake_server_release(&fake);
        unmount_writing(&fake, server, volume, fp);
        afp_server_release(server);
        return ret ? ret : 3;
    }

    unmounts = points_count(&counts[AFPC_POINT_UNMOUNTS_WAIT]);

    if (await_arrival(AFPC_POINT_CALL_WAIT, waits) != 0) {
        ret = 4;
    } else if (start_call(&x, CASE_EXIT, volume, NULL, NULL, NULL) != 0) {
        ret = 5;
    } else {
        exiting = 1;

        if (await_call_or_arrival(&x, AFPC_POINT_UNMOUNTS_WAIT, unmounts) != 0
                || points_count(&x.done) != 0) {
            ret = 6;
        }
    }

    afp_fake_server_release(&fake);

    if (end_call(&d) != 0 || (exiting && end_call(&x) != 0)) {
        ret = ret ? ret : 7;
    } else if (ret == 0 && (d.result != 0 || x.result != 0
                            || afp_fake_server_count(&fake, afpCloseFork)
                            != closes + 1)) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    /* The detach freed the fork's record and removed the server. */
    afp_fake_server_stop_listening(&fake);
    afp_server_release(server);
    return ret;
}

/*!
 * @brief A fork whose write the server refused gives its file no length: the
 *        failure lets its held bytes go and gives its entry back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_fork_gives_its_file_no_length(void)
{
    static char data[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_listing l;
    struct case_call w;
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 84);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (start_write(&w, &fake.volume, fp, data, sizeof(data), 0, 0) != 0) {
        stop_writing(&fake, fp);
        return 2;
    }

    /* The quantum returns with its refusal held; 100 bytes wait behind it. */
    if (afp_fake_server_wait_held(&fake) != 0
            || await_call_or_arrival(&w, AFPC_POINT_CALL_WAIT, waits) != 0
            || points_count(&w.done) == 0) {
        ret = 3;
    } else if (ml_write(&fake.volume, data, 100, WRITE_QUANTUM, 0, fp) != 100) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (end_call(&w) != 0 || w.result != (int) sizeof(data)) {
        ret = ret ? ret : 5;
    } else if (ret == 0 && (settle(fake.server) != 0
                            || rings_behind_taken(fake.server) != 0)) {
        ret = 6;
    } else if (ret == 0 && (ml_readdir(&fake.volume, "/", &l) != 0
                            || l.count != 1 || l.entries[0].size != 0)) {
        ret = 7;
    }

    afp_listing_free(&l);

    if (ml_close(&fake.volume, fp) != -ENOSPC && ret == 0) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A Finder information handle whose name left the cache follows the
 *        bytes a fork of another spelling holds, by the node ID it asks
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_finder_information_handle_follows_another_spelling(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *info = NULL;
    char data[100];
    unsigned int wrote;
    unsigned int set;
    unsigned int looked;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fill(data, sizeof(data), 0, 85);

    if (ml_open(&fake.volume, "/.AppleDouble/FILE.finderinfo", O_WRONLY,
                &info) != 0) {
        info = NULL;
        ret = 2;
    }

    refuse_sends(fp);

    if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                     != (int) sizeof(data) || written_out(fake.server) != 0)) {
        ret = 3;
    }

    refuse_sends(NULL);

    /* The handle outlives its name's record, as past the cache's time. */
    if (ret == 0) {
        dir_cache_remove(&fake.volume, info->did, info->name);

        if (ml_write(&fake.volume, data, 32, 0, 0, info) != 32) {
            ret = 4;
        }
    }

    wrote = recorded(&fake, afpWriteExt, 0);
    set = recorded(&fake, afpSetFileDirParms, 0);
    looked = recorded(&fake, afpGetFileDirParms,
                      afp_fake_server_count(&fake, afpGetFileDirParms) - 1);

    if (ret == 0 && (wrote == UINT_MAX || set == UINT_MAX || looked < wrote
                     || looked > set)) {
        ret = 5;
    } else if (ret == 0 && ((info && ml_close(&fake.volume, info) != 0)
                            || ml_close(&fake.volume, fp) != 0
                            || !landed(0, sizeof(data), 85))) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(info);
    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A mount's reads ahead and writes behind start by their own counts
 *
 * @param[in] writes  1 for writebehind 4 and readahead 0, 0 for the reverse,
 *                    where another file's open beside the writer walks no gates
 * @returns 0, or the number of the step that failed
 */
static int utest_each_count_starts_its_own(int writes)
{
    static char data[WRITE_QUANTUM];
    static char got[64U * 1024U];
    struct afp_fake_server fake;
    struct afp_file_info *fp = NULL;
    struct afp_file_info *other = NULL;
    struct case_call w;
    unsigned int waits;
    unsigned int walks;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.read_file = 1;
    fake.read_pattern = 1;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.params_date = htonl(1700000000);
    fake.data_length = 8 * WRITE_QUANTUM;
    fake.hold = afpWriteExt;
    reset_points();

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = WRITE_QUANTUM;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fill(data, sizeof(data), 0, 86);

    if (ml_start_deferred_sender(&fake.volume, writes ? 0 : 4, writes ? 4 : 0,
                                 1) != 0
            || ml_open(&fake.volume, "/file", O_RDWR, &fp) != 0) {
        fp = NULL;
        ret = 2;
    } else if (ml_read(&fake.volume, got, sizeof(got), 0, fp, &eof)
               != (int) sizeof(got)
               || rings_windows_taken(fake.server) != (writes ? 0U : 1U)) {
        ret = 3;
    } else if (!writes) {
        walks = points_count(&counts[AFPC_POINT_GATE_WALK]);

        if (ml_open(&fake.volume, "/other", O_RDONLY, &other) != 0) {
            other = NULL;
            ret = 4;
        } else if (points_count(&counts[AFPC_POINT_GATE_WALK]) != walks) {
            ret = 5;
        }
    }

    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ret == 0 && start_write(&w, &fake.volume, fp, data, sizeof(data), 0, 0)
            != 0) {
        ret = 6;
    } else if (ret == 0) {
        /* Behind, the write has returned; through, it waits for its reply. */
        if (afp_fake_server_wait_held(&fake) != 0
                || await_call_or_arrival(&w, AFPC_POINT_CALL_WAIT, waits) != 0
                || points_count(&w.done) != (unsigned int) writes) {
            ret = 7;
        }

        afp_fake_server_release(&fake);

        if (end_call(&w) != 0 || w.result != (int) sizeof(data)) {
            ret = ret ? ret : 8;
        }
    }

    afp_fake_server_release(&fake);

    if (other) {
        ml_close(&fake.volume, other);
        fork_record_put(other);
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A volume has bytes that may still leave until their fork fails: the
 *        refusal's answer, logged once, gives the fork's entry back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_bytes_that_may_leave_end_with_a_failure(void)
{
    static char data[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 87);

    if (rings_behind_taken(fake.server) != 0) {
        ret = 2;
    } else if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
               != (int) sizeof(data) || afp_fake_server_wait_held(&fake) != 0
               || ml_write(&fake.volume, data, 100, WRITE_QUANTUM, 0, fp) != 100
               || rings_behind_taken(fake.server) != 1) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(fake.server) != 0
                     || logged_times("File 'file': write not acknowledged")
                     != 1)) {
        ret = 4;
    } else if (ret == 0 && (rings_behind_taken(fake.server) != 0
                            || afp_fake_server_count(&fake, afpWriteExt)
                            != 1)) {
        ret = 5;
    }

    if (ml_close(&fake.volume, fp) != -ENOSPC && ret == 0) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/* The files of utest_a_shutdown_notice_sends_each_file_once(), past the 64
 * a drain keeps on its stack */
#define NOTICED_FILES 65U

/*!
 * @brief A shutdown notice lands what each file holds, once, before it ends
 *        its connection
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_shutdown_notice_sends_each_file_once(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *forks[NOTICED_FILES];
    char data[10];
    char path[16];
    unsigned int opened = 0;
    unsigned int stored;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 1;
    pthread_mutex_unlock(&points_lock);

    while (opened < NOTICED_FILES && ret == 0) {
        const off_t at = (off_t) opened * SHORT_WRITE;
        snprintf(path, sizeof(path), "/f%02u", opened);
        fill(data, sizeof(data), (uint64_t) at, 88);

        if (ml_open(volume, path, O_RDWR, &forks[opened]) != 0) {
            ret = 2;
        } else if (ml_write(volume, data, sizeof(data), at, 0,
                            forks[opened++]) != (int) sizeof(data)) {
            ret = 3;
        }
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 0;
    stored = end_stores;
    pthread_mutex_unlock(&points_lock);

    /* The notice goes ahead of a barrier's answer; its drain lands every
     * file's bytes before its end ends the connection. */
    if (ret == 0 && written_out(server) != 0) {
        ret = 4;
    } else if (ret == 0) {
        afp_fake_server_notice(&fake, afpGetSrvrMsg, 0);
        (void) afp_getsrvrmsg(server, AFPMESG_LOGIN, 1, NULL);

        if (await_point_count(&end_stores, stored + 1) != 0) {
            ret = 5;
        } else if (written_out(server) != NOTICED_FILES
                   || rings_behind_taken(server) != 0) {
            ret = 6;
        }
    }

    for (unsigned int i = 0; ret == 0 && i < NOTICED_FILES; i++) {
        if (!landed(i * SHORT_WRITE, sizeof(data), 88)) {
            ret = 7;
        }
    }

    for (unsigned int i = 0; i < opened; i++) {
        ml_close(volume, forks[i]);
        fork_record_put(forks[i]);
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A write under the suspend's name goes through, waiting for its
 *        reply, and once the name is cleared goes behind again
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_session_going_to_sleep_writes_through(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call w;
    char data[200];
    unsigned char found;
    unsigned int waits;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 89);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (!afpc_dsi_take_ending(fake.server, DSI_ENDING_SUSPEND, &found)
            || start_write(&w, &fake.volume, fp, data, 100, 0, 0) != 0) {
        stop_writing(&fake, fp);
        return 2;
    }

    if (afp_fake_server_wait_held(&fake) != 0
            || await_call_or_arrival(&w, AFPC_POINT_CALL_WAIT, waits) != 0
            || points_count(&w.done) != 0) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (end_call(&w) != 0 || w.result != 100) {
        ret = ret ? ret : 4;
    } else if (ret == 0
               && !afpc_dsi_clear_ending(fake.server, DSI_ENDING_SUSPEND)) {
        ret = 5;
    }

    hold_again(&fake, afpWriteExt);
    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ret == 0 && start_write(&w, &fake.volume, fp, data + 100, 100, 100, 0)
            != 0) {
        ret = 6;
    } else if (ret == 0) {
        if (afp_fake_server_wait_held(&fake) != 0
                || await_call_or_arrival(&w, AFPC_POINT_CALL_WAIT, waits) != 0
                || points_count(&w.done) == 0) {
            ret = 7;
        }

        afp_fake_server_release(&fake);

        if (end_call(&w) != 0 || w.result != 100) {
            ret = ret ? ret : 8;
        }
    }

    afp_fake_server_release(&fake);

    if (ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 9;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                            || !landed(0, sizeof(data), 89))) {
        ret = 10;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A write on a session that sleeps fails, and once it is awake the
 *        fork writes behind
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_on_a_sleeping_session_fails(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char data[100];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 90);
    __atomic_store_n(&fake.server->connect_state, SERVER_STATE_DISCONNECTED,
                     __ATOMIC_RELEASE);
    afpc_dsi_store_suspended(fake.server);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp) != -EIO) {
        ret = 2;
    }

    __atomic_store_n(&fake.server->connect_state, SERVER_STATE_CONNECTED,
                     __ATOMIC_RELEASE);
    (void) afpc_dsi_take_suspended(fake.server);

    if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                     != (int) sizeof(data)
                     || ml_fsync(&fake.volume, fp) != 0
                     || afp_fake_server_count(&fake, afpWriteExt) != 1
                     || !landed(0, sizeof(data), 90))) {
        ret = 3;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A whole piece whose send does not leave fails its write, holding
 *        none of its bytes, and the fork's next write lands
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_quantum_that_cannot_leave_fails_its_write(void)
{
    static char data[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 91);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp) != -EIO
            || rings_behind_taken(fake.server) != 0) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                     != (int) sizeof(data)
                     || ml_fsync(&fake.volume, fp) != 0
                     || afp_fake_server_count(&fake, afpWriteExt) != 1
                     || !landed(0, sizeof(data), 91))) {
        ret = 3;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A stat with no record shows a fork's held bytes, under another
 *        spelling by its fetch's node ID, and none of another node ID's fork
 *
 * @param[in] path   the stat's path: the fork's, or another spelling of it
 * @param[in] other  1 for a fork whose node ID is not its name's file's
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_shows_held_bytes(const char *path, int other)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct stat st;
    char data[100];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 92);
    __atomic_add_fetch(&fp->cnid, (unsigned int) other, __ATOMIC_RELAXED);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 2;
    } else {
        dir_cache_remove(&fake.volume, AFP_ROOT_DID, "file");
        dir_cache_remove(&fake.volume, AFP_ROOT_DID, "FILE");

        if (ml_getattr(&fake.volume, path, &st) != 0
                || st.st_size != (off_t)(other ? 0 : sizeof(data))) {
            ret = 3;
        } else if (written_out(fake.server) != 0) {
            ret = 4;
        }
    }

    refuse_sends(NULL);

    if (ret == 0 && (ml_flush(fp) != 0
                     || !landed(0, sizeof(data), 92))) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/* The pairs of writes a stat races, each pair flushed: enough for a stat that
 * could miss one to miss one in every run */
#define RACED_WRITES 5000U

/* A thread that writes at its file's end and flushes, over and over */
struct flushing_writer {
    struct afp_volume *volume;
    struct afp_file_info *fp;
    uint64_t reached;   /*!< the end of the last write that returned; atomic */
    int done;           /*!< atomic */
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

    for (unsigned int i = 0; i < RACED_WRITES && !w->failed; i++) {
        const off_t at = (off_t) i * 2 * (off_t) sizeof(data);

        if (ml_write(w->volume, data, sizeof(data), at, 0, w->fp)
                != (int) sizeof(data)
                || ml_write(w->volume, data, sizeof(data),
                            at + (off_t) sizeof(data), 0, w->fp)
                != (int) sizeof(data)) {
            w->failed = 1;
        } else {
            __atomic_store_n(&w->reached, (uint64_t) at + 2 * sizeof(data),
                             __ATOMIC_RELEASE);
            w->failed = ml_fsync(w->volume, w->fp) != 0;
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
    struct afp_file_info *fp;
    struct flushing_writer w;
    struct stat st;
    pthread_t thread;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&w, 0, sizeof(w));
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    w.volume = &fake.volume;
    w.fp = fp;

    if (pthread_create(&thread, NULL, write_and_flush, &w) != 0) {
        stop_writing(&fake, fp);
        return 2;
    }

    while (!__atomic_load_n(&w.done, __ATOMIC_ACQUIRE)) {
        uint64_t reached = __atomic_load_n(&w.reached, __ATOMIC_ACQUIRE);

        if (ml_getattr(&fake.volume, "/file", &st) != 0) {
            ret = ret ? ret : 3;
        } else if ((uint64_t) st.st_size < reached && ret == 0) {
            ret = 4;
        }
    }

    pthread_join(thread, NULL);

    if (ret == 0 && w.failed) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief No change by path overtakes bytes that cannot leave: it answers EIO
 *        and sends nothing, and once they can it follows them
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_no_request_overtakes_bytes_that_cannot_leave(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct utimbuf times = { 1700000000, 1700000000 };
    char data[100];
    unsigned int wrote;
    unsigned int set;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 93);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || written_out(fake.server) != 0) {
        ret = 2;
    } else if (ml_utime(&fake.volume, "/file", &times) != -EIO
               || afp_fake_server_count(&fake, afpSetFileDirParms) != 0) {
        ret = 3;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_utime(&fake.volume, "/file", &times) != 0) {
        ret = 4;
    } else if (ret == 0 && ((wrote = recorded(&fake, afpWriteExt, 0))
                            == UINT_MAX
                            || (set = recorded(&fake, afpSetFileDirParms, 0))
                            == UINT_MAX || set < wrote)) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A write that fills a held run whose send does not leave answers EIO
 *        and leaves none of its bytes, a stat showing the run's end
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_write_leaves_none_of_its_bytes(void)
{
    static char data[100 + WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct stat st;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 94);
    refuse_sends(fp);

    if (ml_write(&fake.volume, data, 100, 0, 0, fp) != 100) {
        ret = 2;
    } else if (ml_write(&fake.volume, data + 100, WRITE_QUANTUM, 100, 0, fp)
               != -EIO) {
        ret = 3;
    } else if (ml_getattr(&fake.volume, "/file", &st) != 0
               || st.st_size != 100) {
        ret = 4;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_fsync(&fake.volume, fp) != 0) {
        ret = 5;
    }

    if (ml_close(&fake.volume, fp) != 0 && ret == 0) {
        ret = 6;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 1
                            || fake.data_length != 100
                            || !landed(0, 100, 94))) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A FLUSH beside another thread's reconnect waits for its end and
 *        lands the bytes, or makes no attempt of its own and lets them go
 *
 * @param[in] failed  1 for a reconnect whose login the server refuses
 * @returns 0, or the number of the step that failed
 */
static int utest_bytes_a_close_cannot_send_go_with_the_fork(int failed)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call r;
    struct case_call f;
    char data[100];
    unsigned int attempts;
    unsigned int waits;
    int reconnecting = 0;
    int flushing = 0;
    int closed;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 95 + failed);
    hold_acts(1);
    refuse_sends(fp);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)) {
        ret = 2;
    }

    refuse_sends(NULL);
    attempts = points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT]);

    if (ret == 0 && drop_live_session(&fake) != 0) {
        ret = 3;
    } else if (ret == 0) {
        hold_again(&fake, afpLogin);

        if (start_call(&r, CASE_RECONNECT, volume, NULL, NULL, NULL) != 0) {
            ret = 4;
        } else {
            reconnecting = 1;
            waits = points_count(&counts[AFPC_POINT_AWAIT_WAIT]);

            if (afp_fake_server_wait_held(&fake) != 0) {
                ret = 5;
            } else if (start_call(&f, CASE_FLUSH, volume, fp, NULL, NULL)
                       != 0) {
                ret = 6;
            } else {
                flushing = 1;

                if (await_call_or_arrival(&f, AFPC_POINT_AWAIT_WAIT, waits)
                        != 0 || points_count(&f.done) != 0) {
                    ret = 7;
                }
            }
        }
    }

    if (failed) {
        afp_fake_server_refuse(&fake, afpLogin);
    }

    afp_fake_server_release(&fake);

    if ((reconnecting && end_call(&r) != 0)
            || (flushing && end_call(&f) != 0)) {
        ret = ret ? ret : 8;
    } else if (ret == 0 && (r.result != failed
                            || f.result != (failed ? -EIO : 0))) {
        ret = 9;
    }

    afp_fake_server_refuse(&fake, 0);
    closed = ml_close(volume, fp);
    fork_record_put(fp);

    if (ret == 0 && (closed != (failed ? -EIO : 0)
                     || points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT])
                     != attempts + 1)) {
        ret = 10;
    } else if (ret == 0 && failed
               && (!was_logged("File 'file': 100 written bytes lost")
                   || afp_fake_server_count(&fake, afpWriteExt) != 0)) {
        ret = 11;
    } else if (ret == 0 && !failed && !landed(0, sizeof(data), 95)) {
        ret = 12;
    }

    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, NULL);
    return ret;
}

/*!
 * @brief A write whose send does not leave gives its file no length: a
 *        listing shows the end of the fork's write on its way alone
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_write_gives_no_length(void)
{
    static char data[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_listing l;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 1;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    fake.hold = afpWriteExt;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 97);

    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    }

    refuse_sends(fp);

    if (ret == 0 && ml_write(&fake.volume, data, sizeof(data),
                             10 * WRITE_QUANTUM, 0, fp) != -EIO) {
        ret = 3;
    }

    refuse_sends(NULL);

    if (ret == 0 && (ml_readdir(&fake.volume, "/", &l) != 0 || l.count != 1
                     || l.entries[0].size != WRITE_QUANTUM)) {
        ret = 4;
    }

    afp_listing_free(&l);
    afp_fake_server_release(&fake);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A Finder information write under another spelling of the name
 *        follows the bytes the fork holds, by the node ID its record holds
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_finder_information_follows_a_fork_of_another_spelling(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct stat st;
    char data[100];
    unsigned int wrote;
    unsigned int set;
    unsigned int looked;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 98);

    /* The kernel's lookup of the set's path gives the cache its node ID. */
    if (ml_getattr(&fake.volume, "/FILE", &st) != 0) {
        ret = 2;
    }

    refuse_sends(fp);

    if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
                     != (int) sizeof(data) || written_out(fake.server) != 0)) {
        ret = 3;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_setfinderinfo(&fake.volume, "/FILE", data, 32) != 0) {
        ret = 4;
    }

    wrote = recorded(&fake, afpWriteExt, 0);
    set = recorded(&fake, afpSetFileDirParms, 0);
    looked = recorded(&fake, afpGetFileDirParms,
                      afp_fake_server_count(&fake, afpGetFileDirParms) - 1);

    if (ret == 0 && (wrote == UINT_MAX || set == UINT_MAX || looked < wrote
                     || looked > set)) {
        ret = 5;
    } else if (ret == 0 && (ml_flush(fp) != 0
                            || !landed(0, sizeof(data), 98))) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A copy on the server follows the bytes its source's writer holds
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_server_copy_follows_held_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *writer = NULL;
    struct afp_file_info *in = NULL;
    struct afp_file_info *out = NULL;
    char data[100];
    unsigned int wrote;
    unsigned int copied;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(file_bytes, 0, sizeof(file_bytes));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.read_file = 1;
    fake.data_length = COPIED;
    fake.written = file_bytes;
    fake.written_room = sizeof(file_bytes);
    reset_points();

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = WRITE_QUANTUM;
    fake.server->server_type = AFPC_SERVER_TYPE_NETATALK;
    fake.server->flags = kSupportsCopyfile;
    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    fake.volume.mapping = AFP_MAPPING_COMMON;
    fill(data, sizeof(data), 0, 99);

    if (ml_start_deferred_sender(&fake.volume, 0, 4, 1) != 0
            || ml_open(&fake.volume, "/source", O_RDWR, &writer) != 0
            || ml_open(&fake.volume, "/source", O_RDONLY, &in) != 0
            || ml_open(&fake.volume, "/target", O_RDWR | O_CREAT, &out) != 0) {
        ret = 2;
    }

    refuse_sends(writer);

    if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0, writer)
                     != (int) sizeof(data) || written_out(fake.server) != 0)) {
        ret = 3;
    }

    refuse_sends(NULL);

    if (ret == 0) {
        /* The copy reads the source's parameters, then the target's, which
         * a new file has empty; the fake gives every open one length. */
        fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));
        __atomic_store_n(&out->size, 0, __ATOMIC_RELAXED);
        (void) ml_copy_range_within(&fake.volume, in, 0, out, 0, COPIED,
                                    SIZE_MAX);
    }

    wrote = recorded(&fake, afpWriteExt, 0);
    copied = recorded(&fake, afpCopyFile, 0);

    if (ret == 0 && (wrote == UINT_MAX || copied == UINT_MAX
                     || copied < wrote)) {
        ret = 4;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, out, in, writer);
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Writes through two forks of a file reach the server in their order:
 *        the second writer's write lands the first's held bytes first
 *
 * @param[in] append  1 for the second fork's write to be an append
 * @param[in] name    the second fork's path: the first's, or another spelling
 * @returns 0, or the number of the step that failed
 */
static int utest_two_forks_write_in_order(int append, const char *name)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *second = NULL;
    char first[100];
    char later[100];
    const uint64_t at = append ? sizeof(first) : 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(first, sizeof(first), 0, 100);
    fill(later, sizeof(later), at, 101);
    refuse_sends(fp);

    if (ml_write(&fake.volume, first, sizeof(first), 0, 0, fp)
            != (int) sizeof(first) || written_out(fake.server) != 0) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_open(&fake.volume, name, O_RDWR, &second) != 0) {
        second = NULL;
        ret = 3;
    } else if (ret == 0 && ml_write(&fake.volume, later, sizeof(later), 0,
                                    append, second) != (int) sizeof(later)) {
        ret = 4;
    } else if (ret == 0 && (ml_flush(fp) != 0
                            || fake.data_length != at + sizeof(later)
                            || !landed(at, sizeof(later), 101)
                            || (append && !landed(0, sizeof(first), 100)))) {
        ret = 5;
    }

    if (second) {
        ml_close(&fake.volume, second);
        fork_record_put(second);
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A suspend sends what the open files hold before FPZzzzz
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_suspend_sends_what_files_hold(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char data[100];
    unsigned int wrote;
    unsigned int slept;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 102);
    refuse_sends(fp);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && afp_server_suspend(server) != 0) {
        ret = 3;
    } else if (ret == 0 && ((wrote = recorded(&fake, afpWriteExt, 0))
                            == UINT_MAX
                            || (slept = recorded(&fake, afpZzzzz, 0))
                            == UINT_MAX || slept < wrote
                            || !landed(0, sizeof(data), 102))) {
        ret = 4;
    }

    if (ret != 0) {
        give_up_points();
    }

    /* The close fails on the session that sleeps. */
    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief An unmount lands what each fork holds before its frees close them
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_unmount_sends_before_it_closes(void)
{
    static const char *const paths[] = { "/a", "/b", "/c" };
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *forks[3];
    char data[10];
    unsigned int opened = 0;
    unsigned int closes;
    unsigned int wrote;
    unsigned int closed;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 1;
    pthread_mutex_unlock(&points_lock);

    while (opened < 3 && ret == 0) {
        const off_t at = (off_t) opened * SHORT_WRITE;
        fill(data, sizeof(data), (uint64_t) at, 103);

        if (ml_open(volume, paths[opened], O_RDWR, &forks[opened]) != 0) {
            ret = 2;
        } else if (ml_write(volume, data, sizeof(data), at, 0,
                            forks[opened++]) != (int) sizeof(data)) {
            ret = 3;
        }
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 0;
    pthread_mutex_unlock(&points_lock);

    if (ret != 0) {
        close_forks(volume, opened > 0 ? forks[0] : NULL,
                    opened > 1 ? forks[1] : NULL, opened > 2 ? forks[2] : NULL);
        give_up_points();
        unmount_writing(&fake, server, volume, fp);
        return ret;
    }

    /* The last volume's unmount removes the server the case still reads. */
    afp_server_hold(server);
    closes = afp_fake_server_count(&fake, afpCloseFork);

    if (afp_unmount_volume(volume, 1) != 0) {
        ret = 4;
    } else if ((wrote = recorded(&fake, afpWriteExt, 2)) == UINT_MAX
               || (closed = recorded(&fake, afpCloseFork, closes)) == UINT_MAX
               || closed < wrote) {
        ret = 5;
    }

    for (unsigned int i = 0; ret == 0 && i < 3; i++) {
        if (!landed(i * SHORT_WRITE, sizeof(data), 103)) {
            ret = 6;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    /* The unmount freed the records and removed the server. */
    afp_fake_server_stop_listening(&fake);
    afp_server_release(server);
    return ret;
}

/* What follows the 200 bytes of utest_a_listing_beside_a_shorter_write() */
#define SHORTER_HELD 0          /* 50 bytes held */
#define SHORTER_LANDS 1         /* 50 bytes that land */
#define SHORTER_AFTER_A_CUT 2   /* a truncation to nothing, then 50 held */
#define SHORTER_CUT_REFUSED 3   /* a truncation the server refuses */
#define SHORTER_RESOURCE_CUT 4  /* a truncation of the resource fork */

/*!
 * @brief A listing begun with nothing written behind shows the length its
 *        first page listed, whatever the file's fork writes after that page
 *
 * @param[in] what  what follows the 200 bytes that land after the first page
 * @returns 0, or the number of the step that failed
 */
static int utest_a_listing_beside_a_shorter_write(int what)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_listing l;
    struct case_call c;
    char data[200];
    int rc = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.listing_entries = 2;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    fake.params_cnid = 1001;
    fake.hold = afpEnumerateExt2;
    fake.hold_skip = 1;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 104);

    if (start_listing(&c, &fake.volume, "/", &l) != 0) {
        stop_writing(&fake, fp);
        return 2;
    }

    /* The first page, which lists the file, is answered: the 200 bytes land
     * after it, the second page aside. */
    if (afp_fake_server_wait_held(&fake) != 0
            || ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || ml_fsync(&fake.volume, fp) != 0
            || (what == SHORTER_AFTER_A_CUT
                && ml_ftruncate(&fake.volume, fp, 0) != 0)) {
        ret = 3;
    } else if (what == SHORTER_CUT_REFUSED) {
        afp_fake_server_refuse(&fake, afpSetForkParms);
        rc = ml_ftruncate(&fake.volume, fp, 0) != -EACCES;
        afp_fake_server_refuse(&fake, 0);
    } else if (what == SHORTER_RESOURCE_CUT) {
        rc = ml_truncateresourcefork(&fake.volume, "/file", 0) != 0;
    } else {
        refuse_sends(what == SHORTER_LANDS ? NULL : fp);
        rc = ml_write(&fake.volume, data, 50, 0, 0, fp) != 50
             || (what == SHORTER_LANDS && ml_fsync(&fake.volume, fp) != 0);
    }

    if (ret == 0 && rc) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (end_call(&c) != 0 || c.result != 0) {
        ret = ret ? ret : 5;
    } else if (ret == 0 && (l.count != 2 || l.entries[0].cnid != 1001
                            || l.entries[0].size != 0)) {
        ret = 6;
    }

    afp_listing_free(&l);
    refuse_sends(NULL);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A short write beside another thread's reconnect waits for its end
 *        in the send, and its bytes land with no later call
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_short_write_waits_out_another_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call r;
    struct case_call w;
    char data[100];
    unsigned int waits;
    int writing = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 105);
    hold_again(&fake, afpLogin);

    if (drop_live_session(&fake) != 0
            || start_call(&r, CASE_RECONNECT, volume, NULL, NULL, NULL) != 0) {
        afp_fake_server_release(&fake);
        unmount_writing(&fake, server, volume, fp);
        return 2;
    }

    waits = points_count(&counts[AFPC_POINT_AWAIT_WAIT]);

    if (afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else if (start_write(&w, volume, fp, data, sizeof(data), 0, 0) != 0) {
        ret = 4;
    } else {
        writing = 1;

        if (await_call_or_arrival(&w, AFPC_POINT_AWAIT_WAIT, waits) != 0
                || points_count(&w.done) != 0) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);

    if (end_call(&r) != 0 || (writing && end_call(&w) != 0)) {
        ret = ret ? ret : 6;
    } else if (ret == 0 && (r.result != 0 || w.result != (int) sizeof(data))) {
        ret = 7;
    } else if (ret == 0 && (settle(server) != 0
                            || !landed(0, sizeof(data), 105) || fp->behind)) {
        ret = 8;
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/* The quantum of utest_a_held_run_leaves_in_the_new_quantum()'s smaller one */
#define NEW_QUANTUM (8U * 1024U)

/*!
 * @brief A held run leaves in the quantum a reconnect gives: past a shrink, as
 *        many pieces as the writes on their way allow, waiting for no reply
 *
 * @param[in] larger  1 for the larger quantum, 0 for the smaller
 * @returns 0, or the number of the step that failed
 */
static int utest_a_held_run_leaves_in_the_new_quantum(int larger)
{
    static char data[6 * NEW_QUANTUM];
    const uint32_t made = larger ? NEW_QUANTUM : 6 * NEW_QUANTUM;
    const unsigned int sent = larger ? 1 : 4;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    uint64_t len = 0;
    unsigned int used = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.session_quantum = made;
    fake.hold = larger ? 0 : afpWriteExt;
    fake.hold_aside = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 106);
    refuse_sends(fp);

    /* Each write continues the run, which then holds the quantum whole. */
    for (uint32_t at = 0; at < made && ret == 0; at += SHORT_WRITE) {
        if (ml_write(volume, data + at, SHORT_WRITE, at, 0, fp)
                != (int) SHORT_WRITE) {
            ret = 2;
        }
    }

    refuse_sends(NULL);
    fake.session_quantum = larger ? 4 * NEW_QUANTUM : NEW_QUANTUM;

    if (ret == 0 && (drop_live_session(&fake) != 0
                     || afp_server_reconnect(server, mesg, &used,
                                             sizeof(mesg)) != 0)) {
        ret = 3;
    } else if (ret == 0 && (settle(server) != 0
                            || written_out(server) != sent)) {
        ret = 4;
    }

    for (unsigned int i = 0; ret == 0 && i < sent; i++) {
        if (written_at(&fake, i, &len) != i * NEW_QUANTUM
                || len != NEW_QUANTUM) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (settle(server) != 0
                     || written_out(server) != made / NEW_QUANTUM
                     || !landed(0, made, 106) || fp->behind)) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A drain over three forks whose first send's own reconnect fails
 *        makes no second attempt, the others' bytes kept held
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_drain_over_three_forks_makes_one_attempt(void)
{
    static const char *const paths[] = { "/a", "/b", "/c" };
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *forks[3] = { NULL, NULL, NULL };
    char data[10];
    unsigned int attempts;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 107);
    pthread_mutex_lock(&points_lock);
    refusing_all = 1;
    pthread_mutex_unlock(&points_lock);

    for (unsigned int i = 0; i < 3 && ret == 0; i++) {
        if (ml_open(volume, paths[i], O_RDWR, &forks[i]) != 0) {
            forks[i] = NULL;
            ret = 2;
        } else if (ml_write(volume, data, sizeof(data), 0, 0, forks[i])
                   != (int) sizeof(data)) {
            ret = 3;
        }
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 0;
    pthread_mutex_unlock(&points_lock);
    hold_acts(1);
    attempts = points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT]);

    /* The shutdown notice's upcall runs the volume-wide drain. */
    if (ret == 0 && drop_live_session(&fake) != 0) {
        ret = 4;
    } else if (ret == 0) {
        afp_fake_server_refuse(&fake, afpLogin);
        afp_server_shutdown_notice(server);

        if (points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT])
                != attempts + 1 || rings_behind_taken(server) != 3
                || written_out(server) != 0) {
            ret = 5;
        }
    }

    afp_fake_server_refuse(&fake, 0);
    hold_acts(0);
    close_forks(volume, forks[0], forks[1], forks[2]);

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A release after a FLUSH's own failed reconnect makes no attempt, and
 *        its FPCloseFork, kept, goes at the next reconnect
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_after_a_failed_flush_makes_no_attempt(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    char data[100];
    unsigned int attempts;
    unsigned int closes;
    unsigned int kept;
    unsigned int len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 108);
    hold_acts(1);
    refuse_sends(fp);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || drop_live_session(&fake) != 0) {
        ret = 2;
    }

    refuse_sends(NULL);
    afp_fake_server_refuse(&fake, afpLogin);
    attempts = points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT]);
    closes = afp_fake_server_count(&fake, afpCloseFork);

    if (ret == 0 && ml_flush(fp) != -EIO) {
        ret = 3;
    } else if (ret == 0
               && (ml_close(volume, fp) != -EIO
                   || points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT])
                   != attempts + 1)) {
        ret = 4;
    }

    pthread_mutex_lock(&server->unclosed_forks_mutex);
    kept = server->num_unclosed_forks;
    pthread_mutex_unlock(&server->unclosed_forks_mutex);
    afp_fake_server_refuse(&fake, 0);

    if (ret == 0 && kept != 1) {
        ret = 5;
    } else if (ret == 0 && (afp_server_reconnect(server, mesg, &len,
                                                 sizeof(mesg)) != 0
                            || afp_fake_server_count(&fake, afpCloseFork)
                            != closes + 1)) {
        ret = 6;
    }

    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    fork_record_put(fp);
    unmount_writing(&fake, server, volume, NULL);
    return ret;
}

/*!
 * @brief A write under the suspend's name, with bytes held, lands after them
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_write_after_the_mark_lands_after_held_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    char first[100];
    char later[100];
    unsigned char found;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(first, sizeof(first), 0, 109);
    fill(later, sizeof(later), 0, 110);
    refuse_sends(fp);

    if (ml_write(&fake.volume, first, sizeof(first), 0, 0, fp)
            != (int) sizeof(first)) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && (!afpc_dsi_take_ending(fake.server, DSI_ENDING_SUSPEND,
                                           &found)
                     || ml_write(&fake.volume, later, sizeof(later), 0, 0, fp)
                     != (int) sizeof(later)
                     || !afpc_dsi_clear_ending(fake.server,
                                               DSI_ENDING_SUSPEND))) {
        ret = 3;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt) != 2
                            || !landed(0, sizeof(later), 110))) {
        ret = 4;
    }

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A refused fork flushed with no release after it: the FLUSH answers
 *        the refusal and the unmount counts the fork
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refused_fork_flushed_counts_at_the_unmount(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char data[100];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 111);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || settle(server) != 0) {
        ret = 2;
    } else if (ml_flush(fp) != -ENOSPC) {
        ret = 3;
    }

    if (ret != 0) {
        give_up_points();
        unmount_writing(&fake, server, volume, fp);
        return ret;
    }

    /* The last volume's unmount frees the record and removes the server. */
    afp_server_hold(server);

    if (afp_unmount_volume(volume, 1) != 1) {
        ret = 4;
        give_up_points();
    }

    afp_fake_server_stop_listening(&fake);
    afp_server_release(server);
    return ret;
}

/*!
 * @brief A fork answered before a new session, its answer untaken: the close
 *        and the unmount answer 0, and nothing is logged
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_answered_fork_of_a_new_session_loses_nothing(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    char data[100];
    unsigned int len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 112);
    hold_acts(1);

    /* The barrier's reply follows the write's: the answer has come, untaken. */
    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || afp_getsrvrmsg(server, AFPMESG_LOGIN, 1, NULL) != 0) {
        ret = 2;
    }

    server->token.data[0] ^= 1;

    if (ret == 0 && (drop_live_session(&fake) != 0
                     || afp_server_reconnect(server, mesg, &len, sizeof(mesg))
                     != 0
                     || __atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE) != 0)) {
        ret = 3;
    }

    hold_acts(0);

    if (ret == 0 && (settle(server) != 0 || ml_close(volume, fp) != 0)) {
        ret = 4;
    } else if (ret == 0 && was_logged("File 'file'")) {
        ret = 5;
    }

    fork_record_put(fp);

    if (ret != 0) {
        give_up_points();
        unmount_writing(&fake, server, volume, NULL);
        return ret;
    }

    afp_server_hold(server);

    if (afp_unmount_volume(volume, 1) != 0) {
        ret = 6;
        give_up_points();
    }

    afp_fake_server_stop_listening(&fake);
    afp_server_release(server);
    return ret;
}

/*!
 * @brief An exchange asks the node ID of a name the cache holds only under
 *        another spelling, whose fork then takes the other file's
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_exchange_asks_a_node_id_the_cache_lacks(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *spelled = NULL;
    struct afp_file_info *other = NULL;
    struct stat st;
    unsigned int theirs;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    if (ml_open(&fake.volume, "/FILE", O_RDONLY, &spelled) != 0) {
        spelled = NULL;
        ret = 2;
    } else if (ml_open(&fake.volume, "/b", O_RDONLY, &other) != 0) {
        other = NULL;
        ret = 3;
    } else if (ml_getattr(&fake.volume, "/FILE", &st) != 0) {
        ret = 4;
    } else {
        theirs = __atomic_load_n(&other->cnid, __ATOMIC_RELAXED);
        dir_cache_remove(&fake.volume, AFP_ROOT_DID, "file");
        dir_cache_remove(&fake.volume, AFP_ROOT_DID, "b");

        if (ml_exchange(&fake.volume, "/file", "/b") != 0) {
            ret = 5;
        } else if (theirs == 0
                   || __atomic_load_n(&spelled->cnid, __ATOMIC_RELAXED)
                   != theirs) {
            ret = 6;
        }
    }

    close_forks(&fake.volume, spelled, other, NULL);

    if (ret != 0) {
        give_up_points();
    }

    stop_writing(&fake, fp);
    return ret;
}

/* How utest_a_stat_beside_another_reconnect()'s reconnect ends, and the
 * record its stat finds */
#define BESIDE_CONNECTS 0   /* connected, the record held at the start */
#define BESIDE_FORGOTTEN 1  /* failed, the record forgotten meanwhile */
#define BESIDE_UNRECORDED 2 /* failed, no record at the start */
#define BESIDE_RECORDED 3   /* failed, the record held throughout */

/*!
 * @brief A stat whose drain meets another thread's reconnect waits for its
 *        end: connected, the bytes land; failed, EIO with no attempt more
 *
 * A record that holds through the failure answers, the held bytes shown.
 *
 * @param[in] leg  BESIDE_CONNECTS, BESIDE_FORGOTTEN, BESIDE_UNRECORDED or
 *                 BESIDE_RECORDED
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stat_beside_another_reconnect(int leg)
{
    const int fails = leg != BESIDE_CONNECTS;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call r;
    struct case_call s;
    struct stat st;
    char data[100];
    unsigned int attempts;
    unsigned int waits;
    unsigned int asked;
    unsigned int held;
    int reconnecting = 0;
    int stating = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 113);
    hold_acts(1);

    if (leg == BESIDE_UNRECORDED) {
        dir_cache_remove(volume, AFP_ROOT_DID, "file");
    } else if (ml_getattr(volume, "/file", &st) != 0) {
        ret = 2;
    }

    refuse_sends(fp);

    if (ret == 0 && ml_write(volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 3;
    }

    refuse_sends(NULL);
    attempts = points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT]);
    asked = afp_fake_server_count(&fake, afpGetFileDirParms);
    held = points_count(&counts[AFPC_POINT_BEHIND_REFS]);
    hold_at(AFPC_POINT_BEHIND_REFS, server);
    hold_again(&fake, afpLogin);

    /* The stat's drain held past its scan while the connection drops and
     * another thread's reconnect is held at its login. */
    if (ret == 0 && start_call(&s, CASE_STAT, volume, NULL, "/file", NULL)
            != 0) {
        ret = 4;
    } else if (ret == 0) {
        stating = 1;

        if (await_arrival(AFPC_POINT_BEHIND_REFS, held) != 0
                || drop_live_session(&fake) != 0) {
            ret = 5;
        } else if (start_call(&r, CASE_RECONNECT, volume, NULL, NULL, NULL)
                   != 0) {
            ret = 6;
        } else {
            reconnecting = 1;
            waits = points_count(&counts[AFPC_POINT_AWAIT_WAIT]);

            if (afp_fake_server_wait_held(&fake) != 0) {
                ret = 7;
            } else {
                let_go();

                if (await_call_or_arrival(&s, AFPC_POINT_AWAIT_WAIT, waits)
                        != 0 || points_count(&s.done) != 0) {
                    ret = 8;
                }
            }
        }
    }

    let_go();

    if (leg == BESIDE_FORGOTTEN) {
        dir_cache_remove(volume, AFP_ROOT_DID, "file");
    }

    if (fails) {
        afp_fake_server_refuse(&fake, afpLogin);
    }

    afp_fake_server_release(&fake);

    if ((reconnecting && end_call(&r) != 0)
            || (stating && end_call(&s) != 0)) {
        ret = ret ? ret : 9;
    } else if (ret == 0 && (r.result != fails
                            || points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT])
                            != attempts + 1)) {
        ret = 10;
    } else if (ret == 0 && (leg == BESIDE_FORGOTTEN || leg == BESIDE_UNRECORDED)
               && s.result != -EIO) {
        ret = 11;
    } else if (ret == 0 && !fails
               && (s.result != 0 || s.st.st_size != (off_t) sizeof(data)
                   || afp_fake_server_count(&fake, afpWriteExt) != 1
                   || !landed(0, sizeof(data), 113))) {
        ret = 12;
    } else if (ret == 0 && leg == BESIDE_RECORDED
               && (s.result != 0 || s.st.st_size != (off_t) sizeof(data)
                   || afp_fake_server_count(&fake, afpGetFileDirParms) != asked
                   || !fp->gated)) {
        ret = 13;
    }

    afp_fake_server_refuse(&fake, 0);
    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A close with no read after a reconnect into a new session gives the
 *        fork's window back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_new_sessions_close_gives_the_window_back(void)
{
    static char got[64U * 1024U];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    int closed;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.read_file = 1;
    fake.read_pattern = 1;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.params_date = htonl(1700000000);
    fake.data_length = 8 * WRITE_QUANTUM;
    reset_points();

    if ((server = mount_counted(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    if (ml_read(volume, got, sizeof(got), 0, fp, &eof) != (int) sizeof(got)
            || rings_windows_taken(server) != 1 || settle(server) != 0) {
        ret = 2;
    }

    server->token.data[0] ^= 1;

    if (ret == 0 && (drop_live_session(&fake) != 0
                     || afp_server_reconnect(server, mesg, &len, sizeof(mesg))
                     != 0
                     || __atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE) != 0)) {
        ret = 3;
    }

    closed = ml_close(volume, fp);
    fork_record_put(fp);

    if (ret == 0 && (closed != 0 || rings_windows_taken(server) != 0)) {
        ret = 4;
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, NULL);
    return ret;
}

/*!
 * @brief A write held behind one on its way, then the session lost: the
 *        unmount counts the forgotten record and frees it with its window
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_unmount_frees_a_lost_sessions_record(void)
{
    static char got[64U * 1024U];
    static char data[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    const unsigned int mapped = __atomic_load_n(&maps, __ATOMIC_RELAXED);
    const unsigned int unmapped = __atomic_load_n(&unmaps, __ATOMIC_RELAXED);
    unsigned int len = 0;
    int eof = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.read_file = 1;
    fake.read_pattern = 1;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.params_date = htonl(1700000000);
    fake.data_length = 8 * WRITE_QUANTUM;
    reset_points();

    if ((server = mount_counted(&fake, 4, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 114);

    if (ml_read(volume, got, sizeof(got), 0, fp, &eof) != (int) sizeof(got)
            || rings_windows_taken(server) != 1 || settle(server) != 0) {
        ret = 2;
    }

    hold_again(&fake, afpWriteExt);

    if (ret == 0 && (ml_write(volume, data, sizeof(data), 0, 0, fp)
                     != (int) sizeof(data)
                     || afp_fake_server_wait_held(&fake) != 0
                     || ml_write(volume, data, 100, WRITE_QUANTUM, 0, fp)
                     != 100)) {
        ret = 3;
    }

    /* The drop fails the write on its way; a new session forgets the fork. */
    server->token.data[0] ^= 1;

    if (ret == 0 && (drop_live_session(&fake) != 0
                     || afp_server_reconnect(server, mesg, &len, sizeof(mesg))
                     != 0)) {
        ret = 4;
    }

    afp_fake_server_release(&fake);
    afp_server_hold(server);

    if (afp_unmount_volume(volume, 1) != 1 && ret == 0) {
        ret = 5;
    } else if (ret == 0 && (rings_windows_taken(server) != 0
                            || rings_behind_taken(server) != 0)) {
        ret = 6;
    }

    afp_fake_server_stop_listening(&fake);
    afp_server_release(server);

    /* The server's free unmapped its spares. */
    if (ret == 0 && __atomic_load_n(&maps, __ATOMIC_RELAXED) - mapped
            != __atomic_load_n(&unmaps, __ATOMIC_RELAXED) - unmapped) {
        ret = 7;
    }

    if (ret != 0) {
        give_up_points();
    }

    return ret;
}

/*!
 * @brief A write through a fork opened with the flag waits for the server
 *
 * @param[in] flag  O_DSYNC or O_DIRECT
 * @returns 0, or the number of the step that failed
 */
static int utest_flagged_writes_wait_for_the_server(int flag)
{
    static char data[WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *flagged = NULL;
    struct case_call w;
    unsigned int waits;
    int writing = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* Files of their own, so no fork gates another. */
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 110);
    hold_again(&fake, afpWriteExt);

    if (ml_open(&fake.volume, "/other", O_WRONLY | flag, &flagged) != 0) {
        flagged = NULL;
        ret = 2;
    } else {
        waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

        if (start_write(&w, &fake.volume, flagged, data, sizeof(data), 0,
                        0) != 0) {
            ret = 3;
        } else {
            writing = 1;

            /* Its own answer is waited for before it returns. */
            if (await_call_or_arrival(&w, AFPC_POINT_CALL_WAIT, waits) != 0
                    || points_count(&w.done) != 0) {
                ret = 4;
            }
        }
    }

    afp_fake_server_release(&fake);

    if (writing && end_call(&w) != 0) {
        ret = ret ? ret : 5;
    } else if (ret == 0 && (w.result != (int) sizeof(data)
                            || afp_fake_server_count(&fake, afpWriteExt)
                            != 1)) {
        ret = 6;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, flagged, NULL, NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A write through a fork opened with O_DSYNC lands first the bytes
 *        another fork of the file holds, so the file keeps the newer write
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_flagged_write_lands_held_bytes_first(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *flagged = NULL;
    char older[SHORT_WRITE];
    char newer[SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(older, sizeof(older), 0, 111);
    fill(newer, sizeof(newer), 0, 112);
    refuse_sends(fp);

    if (ml_write(&fake.volume, older, sizeof(older), 0, 0, fp)
            != (int) sizeof(older) || !fp->behind
            || fp->behind->len != sizeof(older)) {
        ret = 2;
    }

    refuse_sends(NULL);

    if (ret == 0 && ml_open(&fake.volume, "/file", O_WRONLY | O_DSYNC,
                            &flagged) != 0) {
        flagged = NULL;
        ret = 3;
    } else if (ret == 0 && ml_write(&fake.volume, newer, sizeof(newer), 0, 0,
                                    flagged) != (int) sizeof(newer)) {
        ret = 4;
    } else if (ret == 0 && (ml_flush(fp) != 0
                            || !landed(0, sizeof(newer), 112))) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, flagged, NULL, NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A write filling a held run sent in a smaller quantum, one piece left
 *        and the next refused, takes back only what the run still holds
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_run_sent_in_pieces_takes_back_only_its_rest(void)
{
    static char data[7 * NEW_QUANTUM];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call w;
    char mesg[MAX_ERROR_LEN];
    unsigned int used = 0;
    unsigned int sent;
    uint64_t len = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.session_quantum = 6 * NEW_QUANTUM;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 115);
    refuse_sends(fp);

    /* A short run held in the larger quantum, no write of the fork out */
    if (ml_write(volume, data, SHORT_WRITE, 0, 0, fp) != (int) SHORT_WRITE) {
        ret = 2;
    }

    refuse_sends(NULL);
    hold_acts(1);
    fake.session_quantum = NEW_QUANTUM;

    if (ret == 0 && (drop_live_session(&fake) != 0
                     || afp_server_reconnect(server, mesg, &used,
                                             sizeof(mesg)) != 0)) {
        ret = 3;
    }

    sent = points_count(&counts[AFPC_POINT_BEHIND_SEND]);
    hold_at(AFPC_POINT_BEHIND_SEND, fp);

    /* The write fills the run; its first piece leaves, the second is
     * refused. */
    if (ret == 0 && start_write(&w, volume, fp, data + SHORT_WRITE,
                                6 * NEW_QUANTUM, SHORT_WRITE, 0) != 0) {
        ret = 4;
    } else if (ret == 0) {
        if (await_arrival(AFPC_POINT_BEHIND_SEND, sent) != 0) {
            ret = 5;
        }

        refuse_sends(fp);
        let_go();

        if (end_call(&w) != 0 || (ret == 0 && w.result != -EIO)) {
            ret = ret ? ret : 6;
        } else if (ret == 0 && fp->behind && fp->behind->len != 0) {
            ret = 7;
        }
    }

    /* A wrapped run would send what no write gave it. */
    if (ret == 0) {
        refuse_sends(NULL);
    }

    hold_acts(0);

    if (ret == 0 && (ml_flush(fp) != 0 || settle(server) != 0)) {
        ret = 8;
    } else if (ret == 0 && (written_at(&fake, 0, &len) != 0
                            || len != NEW_QUANTUM
                            || afp_fake_server_count(&fake, afpWriteExt) != 1
                            || !landed(0, NEW_QUANTUM, 115))) {
        ret = 9;
    }

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A drain whose first held run meets the failed reconnect sends nothing
 *        more, though a write of that fork on its way then fails it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_drain_sends_nothing_past_a_refusal(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *first = NULL;
    struct case_call d;
    char data[SHORT_WRITE];
    unsigned int attempts = 0;
    unsigned int sent;
    int draining = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 116);
    hold_acts(1);
    refuse_sends(fp);

    /* The file opened later comes first in the walk. */
    if (ml_write(volume, data, 10, 0, 0, fp) != 10) {
        ret = 2;
    } else if (ml_open(volume, "/first", O_RDWR, &first) != 0) {
        first = NULL;
        ret = 3;
    }

    refuse_sends(NULL);
    hold_again(&fake, afpWriteExt);

    /* Its bytes held behind its write on its way */
    if (ret == 0 && (ml_write(volume, data, sizeof(data), 0, 0, first)
                     != (int) sizeof(data)
                     || afp_fake_server_wait_held(&fake) != 0
                     || ml_write(volume, data, 10, ELSEWHERE, 0, first) != 10
                     || !first->behind || first->behind->len != 10)) {
        ret = 4;
    }

    sent = points_count(&counts[AFPC_POINT_BEHIND_SEND]);
    hold_at(AFPC_POINT_BEHIND_SEND, first);

    if (ret == 0 && start_call(&d, CASE_NOTICE, volume, NULL, NULL,
                               NULL) != 0) {
        ret = 5;
    } else if (ret == 0) {
        draining = 1;

        if (await_arrival(AFPC_POINT_BEHIND_SEND, sent) != 0) {
            ret = 6;
        }

        afp_fake_server_refuse(&fake, afpLogin);

        if (drop_live_session(&fake) != 0) {
            ret = ret ? ret : 7;
        }

        afp_fake_server_release(&fake);
        attempts = points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT]);
    }

    let_go();

    if (draining && end_call(&d) != 0) {
        ret = ret ? ret : 8;
    } else if (ret == 0 && (points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT])
                            != attempts + 1 || !fp->behind
                            || fp->behind->len != 10)) {
        ret = 9;
    }

    afp_fake_server_refuse(&fake, 0);
    hold_acts(0);
    close_forks(volume, first, NULL, NULL);

    if (ret != 0) {
        give_up_points();
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A refused write leaves the later writes' replies to be read: the
 *        fsync waits for each, then answers the refusal
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_refusal_gives_no_reply_up(void)
{
    static char data[4 * WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct case_call s;
    unsigned int waits;
    int syncing = 0;
    int closed = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    fake.refusal = kFPDiskFull;
    fake.hold = afpWriteExt;
    fake.hold_skip = 1;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fill(data, sizeof(data), 0, 117);

    /* Four quanta on their way, each refused, the second's refusal aside: the
     * others' replies are read before the fsync's take */
    if (ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data) || afp_fake_server_wait_held(&fake) != 0
            || settle(fake.server) != 0) {
        ret = 2;
    }

    waits = points_count(&counts[AFPC_POINT_CALL_WAIT]);

    if (ret == 0 && start_call(&s, CASE_FSYNC, &fake.volume, fp, NULL,
                               NULL) != 0) {
        ret = 3;
    } else if (ret == 0) {
        syncing = 1;

        if (await_call_or_arrival(&s, AFPC_POINT_CALL_WAIT, waits) != 0
                || points_count(&s.done) != 0
                || afp_getsrvrmsg(fake.server, AFPMESG_LOGIN, 1, NULL) != 0
                || afp_fake_server_count(&fake, afpSyncFork) != 0) {
            ret = 4;
        }
    }

    afp_fake_server_release(&fake);

    if (syncing && end_call(&s) != 0) {
        ret = ret ? ret : 5;
    } else if (ret == 0 && s.result != -ENOSPC) {
        ret = 6;
    } else if (ret == 0) {
        closed = 1;

        if (ml_close(&fake.volume, fp) != -ENOSPC) {
            ret = 7;
        } else if (fake.server->stats.runt_packets != 0
                   || afp_fake_server_count(&fake, afpWriteExt) != 4
                   || logged_times("write not acknowledged") != 1) {
            ret = 8;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    if (closed) {
        fork_record_put(fp);
        fp = NULL;
    }

    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A Finder information write whose file's node ID the server leaves
 *        out drains by the name's hash, waiting on no other file's bytes
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_finder_information_without_a_node_id_drains_by_name(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *info = NULL;
    char data[100];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.volume.extra_flags |= VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
    fill(data, sizeof(data), 0, 119);

    if (ml_open(&fake.volume, "/.AppleDouble/other.finderinfo", O_WRONLY,
                &info) != 0) {
        info = NULL;
        ret = 2;
    }

    /* Another file of the folder holds bytes that cannot leave. */
    refuse_sends(fp);

    if (ret == 0 && ml_write(&fake.volume, data, sizeof(data), 0, 0, fp)
            != (int) sizeof(data)) {
        ret = 3;
    } else if (ret == 0) {
        dir_cache_remove(&fake.volume, info->did, info->name);
        pthread_mutex_lock(&fake.lock);
        fake.params_no_id = fake.params_answers + 1;
        pthread_mutex_unlock(&fake.lock);

        if (ml_write(&fake.volume, data, 32, 0, 0, info) != 32) {
            ret = 4;
        }
    }

    refuse_sends(NULL);

    if (ret == 0 && (ml_flush(fp) != 0
                     || !landed(0, sizeof(data), 119))) {
        ret = 5;
    }

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, info, NULL, NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief Two forks an exchange left with no node ID in one folder, each
 *        holding bytes, show each its own length to a stat and a listing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_two_unnamed_forks_of_a_folder_show_their_own_lengths(void)
{
    static const uint64_t ends[2] = { 2 * SHORT_WRITE, SHORT_WRITE };
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct afp_listing l;
    struct ml_target t[2];
    struct stat st;
    char names[2][110];
    char path[AFPC_MAX_NAME_BYTES + 1];
    char data[2 * SHORT_WRITE];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&l, 0, sizeof(l));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.listing_entries = 2;
    fake.listing_page = 2;
    fake.listing_lengths = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    /* A server other than Netatalk leaves an exchange's forks no node ID. */
    fake.server->server_type = AFPC_SERVER_TYPE_UNKNOWN;
    fill(data, sizeof(data), 0, 120);

    for (unsigned int i = 0; i < 2 && ret == 0; i++) {
        names[i][0] = '/';
        afp_fake_server_listed_name(names[i] + 1, i + 1, 6);

        if (ml_open(&fake.volume, names[i], O_RDWR, &forks[i]) != 0) {
            forks[i] = NULL;
            ret = 2;
        }
    }

    if (ret == 0 && ml_exchange(&fake.volume, names[0], names[1]) != 0) {
        ret = 3;
    }

    pthread_mutex_lock(&points_lock);
    refusing_all = 1;
    pthread_mutex_unlock(&points_lock);

    for (unsigned int i = 0; i < 2 && ret == 0; i++) {
        if (ml_write(&fake.volume, data, ends[i], 0, 0, forks[i])
                != (int) ends[i] || fork_names(&fake.volume, forks[i], &t[i])
                != 0) {
            ret = 4;
        }
    }

    for (unsigned int i = 0; i < 2 && ret == 0; i++) {
        path[0] = '/';
        memcpy(path + 1, t[i].name, sizeof(path) - 1);

        if (ml_getattr(&fake.volume, path, &st) != 0
                || st.st_size != (off_t) ends[i]) {
            ret = 5;
        }
    }

    if (ret == 0 && (ml_readdir(&fake.volume, "/", &l) != 0
                     || l.count != 2)) {
        ret = 6;
    }

    for (uint32_t j = 0; ret == 0 && j < l.count; j++) {
        const char *listed = afp_dirent_name(&l, &l.entries[j]);
        unsigned int i = strcmp(listed, t[0].name) == 0 ? 0 : 1;

        if (strcmp(listed, t[i].name) != 0 || l.entries[j].size != ends[i]) {
            ret = 7;
        }
    }

    afp_listing_free(&l);
    pthread_mutex_lock(&points_lock);
    refusing_all = 0;
    pthread_mutex_unlock(&points_lock);

    if (ret != 0) {
        give_up_points();
    }

    close_forks(&fake.volume, forks[0], forks[1], NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A stat's drain over two forks with no node ID in one folder sends
 *        nothing past the first's refusal, though a refused write then fails it
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_drain_by_name_sends_nothing_past_a_refusal(void)
{
    struct afp_fake_server fake;
    struct afp_file_info *fp;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct case_call s;
    struct ml_target t;
    char names[2][110];
    char path[AFPC_MAX_NAME_BYTES + 1];
    char data[SHORT_WRITE];
    unsigned int written = 0;
    unsigned int sent;
    int stating = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.refusal = kFPDiskFull;
    fake.hold_aside = 1;
    reset_points();

    if (start_writing(&fake, 4, &fp) != 0) {
        return 1;
    }

    fake.server->server_type = AFPC_SERVER_TYPE_UNKNOWN;
    fill(data, sizeof(data), 0, 122);

    for (unsigned int i = 0; i < 2 && ret == 0; i++) {
        names[i][0] = '/';
        afp_fake_server_listed_name(names[i] + 1, i + 1, 6);

        if (ml_open(&fake.volume, names[i], O_RDWR, &forks[i]) != 0) {
            forks[i] = NULL;
            ret = 2;
        }
    }

    if (ret == 0 && ml_exchange(&fake.volume, names[0], names[1]) != 0) {
        ret = 3;
    }

    hold_again(&fake, afpWriteExt);

    /* The first takes the ring's first entry: bytes behind a write aside */
    if (ret == 0 && (ml_write(&fake.volume, data, sizeof(data), 0, 0,
                              forks[0]) != (int) sizeof(data)
                     || afp_fake_server_wait_held(&fake) != 0
                     || ml_write(&fake.volume, data, 10, ELSEWHERE, 0,
                                 forks[0]) != 10)) {
        ret = 4;
    }

    refuse_sends(forks[1]);

    if (ret == 0 && ml_write(&fake.volume, data, 10, 0, 0, forks[1]) != 10) {
        ret = 5;
    }

    refuse_sends(forks[0]);
    written = afp_fake_server_count(&fake, afpWriteExt);
    sent = points_count(&counts[AFPC_POINT_BEHIND_SEND]);
    hold_at(AFPC_POINT_BEHIND_SEND, forks[0]);

    if (ret == 0) {
        fork_names(&fake.volume, forks[0], &t);
        path[0] = '/';
        memcpy(path + 1, t.name, sizeof(path) - 1);

        if (start_call(&s, CASE_STAT, &fake.volume, NULL, path, NULL) != 0) {
            ret = 6;
        } else {
            stating = 1;

            if (await_arrival(AFPC_POINT_BEHIND_SEND, sent) != 0) {
                ret = 7;
            }

            /* The write aside comes back refused once its run's send is. */
            afp_fake_server_refuse(&fake, afpWriteExt);
            afp_fake_server_release(&fake);
        }
    }

    let_go();

    if (stating && end_call(&s) != 0) {
        ret = ret ? ret : 8;
    } else if (ret == 0 && (afp_fake_server_count(&fake, afpWriteExt)
                            != written || !forks[1]->behind
                            || forks[1]->behind->len != 10)) {
        ret = 9;
    }

    afp_fake_server_refuse(&fake, 0);
    refuse_sends(NULL);

    if (ret != 0) {
        give_up_points();
        afp_fake_server_release(&fake);
    }

    close_forks(&fake.volume, forks[0], forks[1], NULL);
    stop_writing(&fake, fp);
    return ret;
}

/*!
 * @brief A FLUSH waiting for a ring place as its connection ends waits
 *        through the end's gap, and its bytes land on the next connection
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_flush_in_the_ends_gap_lands_on_the_next_connection(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_call asks[2];
    struct afp_dirent e[2];
    struct case_call f;
    char data[100];
    unsigned int asked = 0;
    unsigned int places;
    unsigned int waits;
    int flushing = 0;
    int closed = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.replay_cache = 1;
    fake.replay_cache_size = 2;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 118);
    hold_acts(1);
    refuse_sends(fp);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)) {
        ret = 2;
    }

    refuse_sends(NULL);
    hold_again(&fake, afpGetFileDirParms);

    /* Two requests the server holds take the ring's two places. */
    while (ret == 0 && asked < 2) {
        if (afp_getfiledirparms_ask(volume, AFP_ROOT_DID, kFPNodeIDBit,
                                    kFPNodeIDBit, "file", &asks[asked],
                                    &e[asked]) != 0) {
            ret = 3;
        } else {
            asked++;
        }
    }

    places = points_count(&counts[AFPC_POINT_PLACE_WAIT]);
    waits = points_count(&counts[AFPC_POINT_AWAIT_WAIT]);

    if (ret == 0 && (afp_fake_server_wait_held(&fake) != 0
                     || start_call(&f, CASE_FLUSH, volume, fp, NULL,
                                   NULL) != 0)) {
        ret = 4;
    } else if (ret == 0) {
        flushing = 1;

        if (await_arrival(AFPC_POINT_PLACE_WAIT, places) != 0) {
            ret = 5;
        } else {
            hold_at(AFPC_POINT_END_RING, NULL);
            afp_fake_server_drop(&fake);
            afp_fake_server_release(&fake);

            if (await_call_or_arrival(&f, AFPC_POINT_AWAIT_WAIT, waits) != 0
                    || points_count(&f.done) != 0) {
                ret = 6;
            }
        }

        let_go();
    }

    if (flushing && end_call(&f) != 0) {
        ret = ret ? ret : 7;
    } else if (ret == 0 && f.result != 0) {
        ret = 8;
    }

    afp_fake_server_release(&fake);

    /* The ring's end answers the two requests. */
    for (unsigned int i = 0; i < asked; i++) {
        (void) afp_call_wait(&asks[i]);
    }

    hold_acts(0);

    if (ret == 0) {
        closed = 1;

        if (ml_close(volume, fp) != 0 || !landed(0, sizeof(data), 118)) {
            ret = 9;
        }
    }

    if (ret != 0) {
        give_up_points();
    }

    if (closed) {
        fork_record_put(fp);
        fp = NULL;
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A close(2) whose FLUSH's held run met the failed reconnect, a write
 *        on its way then failing the fork, makes one attempt in all
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_whose_flush_lost_a_write_makes_one_attempt(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call f;
    char data[SHORT_WRITE];
    unsigned int attempts = 0;
    unsigned int sent;
    int flushing = 0;
    int closed = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 121);
    hold_acts(1);
    hold_again(&fake, afpWriteExt);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || afp_fake_server_wait_held(&fake) != 0
            || ml_write(volume, data, 10, ELSEWHERE, 0, fp) != 10) {
        ret = 2;
    }

    sent = points_count(&counts[AFPC_POINT_BEHIND_SEND]);
    hold_at(AFPC_POINT_BEHIND_SEND, fp);

    if (ret == 0 && start_call(&f, CASE_FLUSH, volume, fp, NULL, NULL) != 0) {
        ret = 3;
    } else if (ret == 0) {
        flushing = 1;

        if (await_arrival(AFPC_POINT_BEHIND_SEND, sent) != 0) {
            ret = 4;
        }

        afp_fake_server_refuse(&fake, afpLogin);

        if (drop_live_session(&fake) != 0) {
            ret = ret ? ret : 5;
        }

        afp_fake_server_release(&fake);
        attempts = points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT]);
    }

    let_go();

    if (flushing && end_call(&f) != 0) {
        ret = ret ? ret : 6;
    } else if (ret == 0 && f.result != -EIO) {
        ret = 7;
    } else if (ret == 0) {
        closed = 1;

        if (ml_close(volume, fp) != -EIO) {
            ret = 8;
        } else if (points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT])
                   != attempts + 1) {
            ret = 9;
        }
    }

    afp_fake_server_refuse(&fake, 0);
    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    if (closed) {
        fork_record_put(fp);
        fp = NULL;
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A close(2) after a write's held run met the failed reconnect, a write
 *        lost at the drop then failing the fork, makes its one attempt
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_close_after_a_write_lost_a_write_makes_one_attempt(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call w;
    char data[SHORT_WRITE];
    unsigned int attempts;
    unsigned int sent;
    int writing = 0;
    int closed = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 125);
    hold_acts(1);
    hold_again(&fake, afpWriteExt);

    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || afp_fake_server_wait_held(&fake) != 0
            || ml_write(volume, data, 10, ELSEWHERE, 0, fp) != 10) {
        ret = 2;
    }

    sent = points_count(&counts[AFPC_POINT_BEHIND_SEND]);
    hold_at(AFPC_POINT_BEHIND_SEND, fp);

    /* A write that does not continue the run sends the run first. */
    if (ret == 0 && start_write(&w, volume, fp, data, 10, 2 * ELSEWHERE, 0)
            != 0) {
        ret = 3;
    } else if (ret == 0) {
        writing = 1;

        if (await_arrival(AFPC_POINT_BEHIND_SEND, sent) != 0) {
            ret = 4;
        }

        afp_fake_server_refuse(&fake, afpLogin);

        if (drop_live_session(&fake) != 0) {
            ret = ret ? ret : 5;
        }

        afp_fake_server_release(&fake);
    }

    let_go();

    if (writing && end_call(&w) != 0) {
        ret = ret ? ret : 6;
    } else if (ret == 0 && w.result != -EIO) {
        ret = 7;
    }

    /* The server is back; the FLUSH takes the lost write's answer. */
    afp_fake_server_refuse(&fake, 0);
    attempts = points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT]);

    if (ret == 0 && ml_flush(fp) != -EIO) {
        ret = 8;
    } else if (ret == 0) {
        closed = 1;

        if (ml_close(volume, fp) != -EIO) {
            ret = 9;
        } else if (points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT])
                   != attempts + 1) {
            ret = 10;
        }
    }

    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    if (closed) {
        fork_record_put(fp);
        fp = NULL;
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief An fsync whose drain a refusal stops answers EIO, though a write lost
 *        at the drop then fails the refused fork: the fsync's bytes stay held
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_drain_stopped_at_a_refusal_answers_eio(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *forks[2] = { NULL, NULL };
    struct case_call s;
    char names[2][110];
    char data[SHORT_WRITE];
    unsigned int attempts = 0;
    unsigned int sent;
    int syncing = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.hold_aside = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    /* A server other than Netatalk leaves an exchange's forks no node ID, so
     * each is the file of every fork of its folder. */
    server->server_type = AFPC_SERVER_TYPE_UNKNOWN;
    fill(data, sizeof(data), 0, 123);
    hold_acts(1);

    for (unsigned int i = 0; i < 2 && ret == 0; i++) {
        names[i][0] = '/';
        afp_fake_server_listed_name(names[i] + 1, i + 1, 6);

        if (ml_open(volume, names[i], O_RDWR, &forks[i]) != 0) {
            forks[i] = NULL;
            ret = 2;
        }
    }

    if (ret == 0 && ml_exchange(volume, names[0], names[1]) != 0) {
        ret = 3;
    }

    hold_again(&fake, afpWriteExt);

    /* The first takes the ring's first entry: bytes behind a write aside */
    if (ret == 0 && (ml_write(volume, data, sizeof(data), 0, 0, forks[0])
                     != (int) sizeof(data)
                     || afp_fake_server_wait_held(&fake) != 0
                     || ml_write(volume, data, 10, ELSEWHERE, 0, forks[0])
                     != 10)) {
        ret = 4;
    }

    refuse_sends(forks[1]);

    if (ret == 0 && ml_write(volume, data, 10, 0, 0, forks[1]) != 10) {
        ret = 5;
    }

    refuse_sends(forks[0]);
    sent = points_count(&counts[AFPC_POINT_BEHIND_SEND]);
    hold_at(AFPC_POINT_BEHIND_SEND, forks[0]);

    if (ret == 0 && start_call(&s, CASE_FSYNC, volume, forks[1], NULL,
                               NULL) != 0) {
        ret = 6;
    } else if (ret == 0) {
        syncing = 1;

        /* The write aside is lost at the drop while the run's send waits. */
        if (await_arrival(AFPC_POINT_BEHIND_SEND, sent) != 0
                || drop_live_session(&fake) != 0) {
            ret = 7;
        }

        afp_fake_server_release(&fake);
        attempts = points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT]);
    }

    let_go();

    if (syncing && end_call(&s) != 0) {
        ret = ret ? ret : 8;
    } else if (ret == 0 && (s.result != -EIO || !forks[1]->behind
                            || forks[1]->behind->len != 10)) {
        ret = 9;
    } else if (ret == 0 && points_count(&counts[AFPC_POINT_RECONNECT_ATTEMPT])
               != attempts) {
        ret = 10;
    }

    refuse_sends(NULL);
    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    close_forks(volume, forks[0], forks[1], NULL);
    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief A FLUSH whose fork a reconnect into a new session forgets after its
 *        take of answers waits for its write on its way, answering its loss
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_flush_beside_a_new_session_answers_a_lost_write(void)
{
    static char data[2 * WRITE_QUANTUM];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call f;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int answers;
    int flushing = 0;
    int closed = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold_skip = 1;
    fake.hold_aside = 1;
    reset_points();

    if ((server = mount_writing(&fake, &volume, &fp)) == NULL) {
        return 1;
    }

    fill(data, sizeof(data), 0, 124);
    hold_acts(1);
    hold_again(&fake, afpWriteExt);

    /* Two pieces on their way, the first's reply read, the second's aside */
    if (ml_write(volume, data, sizeof(data), 0, 0, fp) != (int) sizeof(data)
            || afp_fake_server_wait_held(&fake) != 0
            || afp_getsrvrmsg(server, AFPMESG_LOGIN, 1, NULL) != 0) {
        ret = 2;
    }

    answers = points_count(&counts[AFPC_POINT_BEHIND_ANSWER]);
    hold_at(AFPC_POINT_BEHIND_ANSWER, fp);

    if (ret == 0 && start_call(&f, CASE_FLUSH, volume, fp, NULL, NULL) != 0) {
        ret = 3;
    } else if (ret == 0) {
        flushing = 1;

        /* Held at the first's answer, its take having found the second out */
        if (await_arrival(AFPC_POINT_BEHIND_ANSWER, answers) != 0) {
            ret = 4;
        }

        /* The server refuses a token it did not give: a new session. */
        server->token.data[0] ^= 1;

        if (ret == 0 && drop_live_session(&fake) != 0) {
            ret = 5;
        }

        afp_fake_server_release(&fake);

        if (ret == 0 && (afp_server_reconnect(server, mesg, &len,
                                              sizeof(mesg)) != 0
                         || __atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE)
                         != 0)) {
            ret = 6;
        }
    }

    let_go();

    if (flushing && end_call(&f) != 0) {
        ret = ret ? ret : 7;
    } else if (ret == 0 && f.result != -EIO) {
        ret = 8;
    } else if (ret == 0) {
        closed = 1;

        if (ml_close(volume, fp) != -EIO) {
            ret = 9;
        }
    }

    hold_acts(0);

    if (ret != 0) {
        give_up_points();
    }

    if (closed) {
        fork_record_put(fp);
        fp = NULL;
    }

    unmount_writing(&fake, server, volume, fp);
    return ret;
}

/*!
 * @brief Run the port's, the deferred sender's, the turn's, the write-behind
 *        ring's, the writes' and the reopened record's checks as TAP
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
    TEST_int(init_uams(), 0, "the login methods are registered");
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_a_try_of_a_held_turn_marks_it_passed(), 0,
             "a try of a held turn marks it passed, returned once");
    TEST_int(utest_tries_against_releases_lose_no_pass(), 0,
             "tries against a holder's releases lose no pass");
    TEST_int(utest_a_released_turn_goes_to_its_waiter(), 0,
             "a release hands the turn to its waiter, the pass kept");
    TEST_int(utest_posts_are_taken_in_their_order(), 0,
             "posts queued on an idle port are taken in their order");
    TEST_int(utest_a_post_queued_twice_keeps_its_place(), 0,
             "a post queued twice keeps its first place");
    TEST_int(utest_the_drop_keeps_the_windows_and_the_servers_posts(), 0,
             "the drop takes the write-behind posts off the port alone");
    TEST_int(utest_an_armed_post_is_queued_at_its_calls_end(1), 0,
             "an arm on a done call queues its post");
    TEST_int(utest_an_armed_post_is_queued_at_its_calls_end(0), 0,
             "an armed call's reply queues its post");
    TEST_int(utest_a_disarmed_post_is_queued_by_no_reply(), 0,
             "a disarmed post is queued by no reply");
    TEST_int(utest_a_waiting_take_ends_at_a_post_and_at_the_close(), 0,
             "a waiting take ends at a post and at the port's close");
    TEST_int(utest_a_reconnect_posts_only_beside_an_entry(0), 0,
             "a reconnect that connects with no write-behind entry taken "
             "queues no post");
    TEST_int(utest_a_reconnect_posts_only_beside_an_entry(1), 0,
             "a reconnect that connects with an entry taken queues the "
             "server's post");
    TEST_int(utest_a_refused_suspend_queues_no_post(), 0,
             "a suspend whose FPZzzzz is refused, nothing written, queues no "
             "post at its clear");
    TEST_int(utest_a_failed_make_gives_the_fork_no_entry(), 0,
             "a write-behind entry's failed make gives none, and the next "
             "take makes it");
    TEST_int(utest_an_entry_given_back_is_taken_again(), 0,
             "a write-behind entry given back is the next fork's, with none "
             "made");
    TEST_int(utest_a_full_ring_gives_the_fork_no_entry(), 0,
             "with 128 write-behind entries taken, the next fork takes none");
    TEST_int(utest_a_rename_and_an_exchange_rewrite_the_entry(), 0,
             "a rename and an exchange rewrite a fork's write-behind entry");
    TEST_int(utest_a_copys_reopen_races_no_reader(), 0,
             "a server copy's reopen races no reader of its destination");
    TEST_int(utest_a_made_sender_keeps_the_counts(), 0,
             "a mount's deferred sender is made with its counts, and the "
             "fake server's stop stops it");
    TEST_int(utest_a_removal_stops_the_sender(0), 0,
             "a removal stops the deferred sender waiting at its port, on "
             "the remover's thread");
    TEST_int(utest_a_removal_stops_the_sender(1), 0,
             "a removal stops the deferred sender held before an act, on "
             "the remover's thread");
    TEST_int(utest_a_post_queued_during_its_act_is_taken_again(1), 0,
             "a completion during the deferred sender's act on its entry "
             "queues the post again");
    TEST_int(utest_a_post_queued_during_its_act_is_taken_again(0), 0,
             "a post with no call during the deferred sender's act on its "
             "entry is taken again");
    TEST_int(utest_a_failed_sender_make_turns_the_counts_off(), 0,
             "a mount whose deferred sender cannot be made has its counts "
             "off, and logs it");
    TEST_int(utest_a_mount_with_nothing_to_defer_makes_no_sender(0), 0,
             "a mount with both counts 0 makes no deferred sender");
    TEST_int(utest_a_mount_with_nothing_to_defer_makes_no_sender(1), 0,
             "a mount on an AFP 2 server makes no deferred sender");
    TEST_int(utest_a_write_returns_before_its_reply(), 0,
             "a write behind returns before its reply, lands, and gives its "
             "entry back with no further call");
    TEST_int(utest_small_writes_join_into_a_quantum(), 0,
             "short writes behind a write on its way leave as one request");
    TEST_int(utest_a_writer_sends_the_held_run_in_its_own_call(), 0,
             "a write that finds bytes held and none out sends them in its "
             "own call");
    TEST_int(utest_a_write_elsewhere_sends_the_held_run_first(), 0,
             "a write that does not continue the held run sends it first");
    TEST_int(utest_a_write_elsewhere_sends_held_bytes_first(), 0,
             "a write elsewhere while the held run cannot leave answers EIO, "
             "the held bytes landing first");
    TEST_int(utest_a_full_run_that_cannot_leave(0), 0,
             "a write that fills a held run that cannot leave, with bytes to "
             "place, answers EIO and takes them back");
    TEST_int(utest_a_full_run_that_cannot_leave(1), 0,
             "a write whose last byte fills a held run that cannot leave "
             "returns its count");
    TEST_int(utest_a_refused_quantum_fails_the_next_write(), 0,
             "a refused write's answer makes the next write answer ENOSPC, "
             "sending nothing");
    TEST_int(utest_a_reply_under_the_turn_queues_no_post(), 0,
             "a reply while a writer holds the turn queues no post, the "
             "writer taking its answer");
    TEST_int(utest_a_write_over_bytes_on_their_way_waits(), 0,
             "a whole piece over bytes on their way waits for their answer");
    TEST_int(utest_an_append_lands_after_held_bytes(), 0,
             "an append after held bytes lands after them");
    TEST_int(utest_fsync_lands_held_bytes_first(), 0,
             "fsync(2) lands held bytes before its FPSyncFork");
    TEST_int(utest_a_flushed_close_syncs_after_held_bytes(), 0,
             "a close that flushes sends FPSyncFork after the held bytes");
    TEST_int(utest_a_close_that_cannot_send_answers_eio(), 0,
             "a close whose held bytes cannot leave answers EIO, sending "
             "none");
    TEST_int(utest_a_full_ring_writes_through(), 0,
             "with 128 write-behind entries taken, the next writer writes "
             "through");
    TEST_int(utest_a_failed_make_writes_through(), 0,
             "a write-behind entry's failed make writes through, and the next "
             "write writes behind");
    TEST_int(utest_a_stat_shows_held_bytes_and_a_truncation(), 0,
             "a stat shows held bytes, and after a truncation the new length");
    TEST_int(utest_a_read_of_an_unwritten_file_takes_no_lock(), 0,
             "a read of a file nobody writes takes no write-behind lock");
    TEST_int(utest_a_second_writer_gates_the_first(), 0,
             "a second writer sends the first's writes through until it "
             "closes");
    TEST_int(utest_a_writers_close_keeps_the_other_writers_gates(0), 0,
             "a third writer's close leaves the other two gated");
    TEST_int(utest_a_writers_close_keeps_the_other_writers_gates(1), 0,
             "a close of another file's writer leaves a writer with no node "
             "ID gated");
    TEST_int(utest_a_stat_beside_an_answer_shows_the_write(), 0,
             "a stat beside a write's answer shows the written length");
    TEST_int(utest_a_listing_shows_held_bytes(), 0,
             "a listing shows a file at the end its held bytes reach");
    TEST_int(utest_a_passed_turn_sends_the_held_bytes(), 0,
             "a try that passes a held turn brings the held bytes at its "
             "release");
    TEST_int(utest_a_forgotten_fork(0), 0,
             "a fork whose writes were answered before a new session answers "
             "EIO at its write and 0 at its close");
    TEST_int(utest_a_forgotten_fork(1), 0,
             "a fork holding bytes at a new session fails, logged once, and "
             "answers EIO at its close");
    TEST_int(utest_a_reconnect_detaches_no_volume(), 0,
             "a reconnect whose volume reopen fails detaches nothing on its "
             "thread");
    TEST_int(utest_a_refused_act_keeps_the_servers_post(), 0,
             "a refused act drops the write-behind posts and keeps the "
             "server's");
    TEST_int(utest_an_entry_taken_again_brings_the_new_files_work(), 0,
             "an act on an entry taken again sends the new file's bytes");
    TEST_int(utest_an_acts_reference_outlives_the_free(), 0,
             "an act's reference outlives the fork's free");
    TEST_int(utest_a_rename_carries_the_entry_to_the_new_name(), 0,
             "a rename carries held bytes to the new name's drain");
    TEST_int(utest_a_stat_ignores_another_files_unnamed_fork(), 0,
             "a stat ignores the held bytes of another file's fork with no "
             "node ID");
    TEST_int(utest_a_stream_of_writes_wakes_the_port_little(), 0,
             "a stream of 1 MiB writes to one file wakes the deferred sender "
             "once");
    TEST_int(utest_a_drain_waits_for_the_write_it_overlaps(), 0,
             "a drain of a held run over a write on its way waits for its "
             "answer");
    TEST_int(utest_a_gated_write_over_unsent_bytes_fails(), 0,
             "a second fork's write over bytes that cannot leave answers EIO, "
             "sending nothing");
    TEST_int(utest_a_truncation_by_path_drains_the_files_forks(), 0,
             "a truncation by path lands another fork's held bytes first");
    TEST_int(utest_a_failed_truncating_open_clears_the_gate(), 0,
             "a failed O_TRUNC open leaves the writer writing behind");
    TEST_int(utest_a_newer_answer_wakes_the_port_once(), 0,
             "a newer write answered before an older one wakes the deferred "
             "sender once until the older reply");
    TEST_int(utest_a_reply_before_the_arm_brings_the_held_bytes(), 0,
             "a reply before the writer's arm brings the held bytes with no "
             "further call");
    TEST_int(utest_a_mount_with_no_sender_writes_through(), 0,
             "a mount whose deferred sender could not be made writes through");
    TEST_int(utest_a_locking_close_unlists_after_its_closefork(), 0,
             "a close on a mount that locks sends FPCloseFork before the "
             "unlisting");
    TEST_int(utest_a_listing_after_a_new_session_shows_the_servers_length(),
             0, "a listing after a new session shows the server's length");
    TEST_int(utest_a_listing_beside_refused_writes_shows_the_servers_length(),
             0, "a listing beside refused writes shows the server's length");
    TEST_int(utest_a_listing_beside_an_answered_write_keeps_its_length(), 0,
             "a listing beside an answered write shows the listed length");
    TEST_int(utest_a_read_of_an_unwritten_file_takes_no_turn(), 0,
             "a read of a file nobody writes takes no fork's turn");
    TEST_int(utest_a_drain_finds_an_entry_past_one_taken_again(0), 0,
             "a read's drain beside an entry taken again finds the writer");
    TEST_int(utest_a_drain_finds_an_entry_past_one_taken_again(1), 0,
             "a stat's drain beside an entry taken again finds the writer");
    TEST_int(utest_an_exchange_carries_the_entry(CARRIED_READ), 0,
             "an exchange carries held bytes to the other name's read");
    TEST_int(utest_an_exchange_carries_the_entry(CARRIED_STAT), 0,
             "an exchange carries held bytes to the other name's stat");
    TEST_int(utest_an_exchange_carries_the_entry(CARRIED_UNNAMED), 0,
             "an exchange that leaves the fork no node ID carries its bytes "
             "to the other name's read");
    TEST_int(utest_a_writer_under_another_spelling_gates_the_moved_fork(), 0,
             "a writer under another spelling lands after a moved fork's held "
             "bytes");
    TEST_int(utest_an_unanswered_exchange_keeps_a_forks_name(), 0,
             "an unanswered exchange under another spelling keeps the fork's "
             "name: a listing raises its held end");
    TEST_int(utest_a_done_exchange_gives_the_new_names_node_ids(), 0,
             "a done exchange gives each moved fork its new name's node ID");
    TEST_int(utest_a_read_beside_an_answers_close_has_the_written_bytes(), 0,
             "a read beside an answer held before its close has the written "
             "bytes");
    TEST_int(utest_a_window_opened_beside_a_held_reply_reads_the_write(), 0,
             "a window opened beside a write whose reply is held reads the "
             "write");
    TEST_int(utest_a_listing_beside_a_change(LISTED_LANDING), 0,
             "a listing beside a landing lists the length after it");
    TEST_int(utest_a_listing_beside_a_change(LISTED_CLOSE), 0,
             "a listing beside a close lists the length after it");
    TEST_int(utest_a_listing_beside_a_change(LISTED_SHORTER), 0,
             "a listing beside a shorter write lists the length after it");
    TEST_int(utest_a_rename_onto_an_open_name_keeps_both_behind(), 0,
             "a rename onto a name another writer has open leaves both "
             "writing behind");
    TEST_int(utest_a_stat_after_a_refused_cut_shows_the_cut(), 0,
             "a stat after a refused truncation that cut the fork shows the "
             "cut");
    TEST_int(utest_an_unnamed_forks_answer_raises_no_other_window(), 0,
             "an answer of a fork with no node ID raises no other file's "
             "window");
    TEST_int(utest_an_apple_reader_beside_a_writer(APPLE_GATED), 0,
             "an Apple reader beside a writer of its file opens no window");
    TEST_int(utest_an_apple_reader_beside_a_writer(APPLE_SPELLINGS), 0,
             "an Apple reader beside a writer under another spelling opens no "
             "window");
    TEST_int(utest_an_apple_reader_beside_a_writer(APPLE_OPENED_FIRST), 0,
             "an Apple reader whose window came first reads the written "
             "bytes");
    TEST_int(utest_an_apple_reader_beside_a_writer(APPLE_EXCHANGED), 0,
             "an Apple reader of a moved writer's new name under another "
             "spelling opens no window");
    TEST_int(utest_an_apple_opener_beside_a_writers_open_reads_the_gate(), 0,
             "an Apple opener held beside a writer's open reads the gate set");
    TEST_int(utest_a_resource_forks_calls_take_no_turn(), 0,
             "a resource fork's write, read and truncation take no turn");
    TEST_int(utest_held_runs_share_the_spares_cap(4), 0,
             "a held run's quantum goes back to the spare list below its cap");
    TEST_int(utest_held_runs_share_the_spares_cap(0), 0,
             "a mount that reads nothing ahead keeps a held run's quantum");
    TEST_int(utest_a_held_quantum_past_the_cap_is_unmapped(), 0,
             "two held runs map two quanta, and past the cap one is unmapped");
    TEST_int(utest_a_held_run_takes_no_quantum_a_give_up_holds(), 0,
             "a held run beside a give-up's wait takes no quantum it holds");
    TEST_int(utest_a_read_only_forks_flush_takes_no_turn(), 0,
             "a read-only fork's FLUSH answers 0 and takes no turn");
    TEST_int(utest_a_call_counts_its_lookups_once(COUNTED_STAT), 0,
             "a stat counts its lookups once, the server's answer and the "
             "cache's");
    TEST_int(utest_a_call_counts_its_lookups_once(COUNTED_BESIDE), 0,
             "a stat the cache answers beside held bytes counts its lookups "
             "once");
    TEST_int(utest_a_call_counts_its_lookups_once(COUNTED_FINDER), 0,
             "a Finder info read the server answers counts its lookups once");
    TEST_int(utest_failure_stays_with_the_fork(), 0,
             "a refused write fails the fork's flush, writes and close");
    TEST_int(utest_a_short_answer_fails_the_fork_as_full(), 0,
             "a write taken short with no error fails the fork's flush, "
             "writes and close with ENOSPC");
    TEST_int(utest_a_handle_without_a_fork_fails_at_once(), 0,
             "a handle a new session left without its fork fails at once");
    TEST_int(utest_a_forgotten_fork_keeps_its_failure(), 0,
             "a failed fork a new session left without its number answers "
             "its failure");
    TEST_int(utest_a_failed_fork_holds_no_request_back(), 0,
             "a fork that failed holds no request of its file back");
    TEST_int(utest_writes_under_a_larger_quantum(0), 0,
             "short writes join into a larger quantum");
    TEST_int(utest_writes_under_a_larger_quantum(1), 0,
             "whole writes under a larger quantum leave as they came");
    TEST_int(utest_a_suspend_sleeps_beside_a_failed_file(), 0,
             "a suspend sleeps beside a file whose write the server refused");
    TEST_int(utest_held_bytes_wait_for_no_other_reply(), 0,
             "no fork's bytes wait for another fork's reply");
    TEST_int(utest_bytes_leave_at_once_with_none_on_their_way(), 0,
             "bytes with none on their way leave at once, their answer kept");
    TEST_int(utest_the_most_writes_are_kept_on_their_way(), 0,
             "a volume set to the most writes keeps that many on their way");
    TEST_int(utest_a_write_without_room_waits(0), 0,
             "a fork keeps no more than the window of writes on their way");
    TEST_int(utest_a_write_without_room_waits(1), 0,
             "a write over bytes on their way waits for their reply");
    TEST_int(utest_held_bytes_wait_for_every_write_on_its_way(), 0,
             "bytes short of a quantum wait for every write of their fork "
             "on its way");
    TEST_int(utest_the_tender_waits_for_no_reply(), 0,
             "the deferred sender takes a reply and waits for none");
    TEST_int(utest_held_bytes_land_first(afpSetFileDirParms), 0,
             "a change of the file's time follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpSetFileParms), 0,
             "a write of the Finder information follows the bytes a fork "
             "holds");
    TEST_int(utest_held_bytes_land_first(afpReadExt), 0,
             "a read of the file follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpSetForkParms), 0,
             "a truncating open follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpGetFileDirParms), 0,
             "a stat whose record holds follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpMoveAndRename), 0,
             "a rename follows the bytes a fork holds");
    TEST_int(utest_held_bytes_land_first(afpExchangeFiles), 0,
             "an exchange follows the bytes a fork holds");
    TEST_int(utest_a_bursts_last_bytes_leave_with_no_call(200, 2, 10), 0,
             "the last bytes of a burst reach the server with no further "
             "call");
    TEST_int(utest_a_bursts_last_bytes_leave_with_no_call(40, 1,
                                                          1048576 - 4096), 0,
             "a reply that comes while its fork's writer is in a call is "
             "taken afterwards");
    TEST_int(utest_a_waiting_writer_holds_no_other_fork(), 0,
             "a writer that waits for a reply holds no other fork's bytes");
    TEST_int(utest_held_bytes_outlast_a_reconnect(), 0,
             "bytes held through a reconnect leave at its end with no call");
    TEST_int(utest_a_suspend_beside_another_fails_at_once(), 0,
             "a suspend beside another fails at once, the mark the first's");
    TEST_int(utest_a_suspend_waits_for_a_write_under_way(), 0,
             "a suspend waits for a write under way");
    TEST_int(utest_an_exit_waits_for_a_detach_under_way(), 0,
             "an exit waits for a detach under way");
    TEST_int(utest_a_failed_fork_gives_its_file_no_length(), 0,
             "a fork that failed gives its file no length");
    TEST_int(utest_finder_information_handle_follows_another_spelling(), 0,
             "a Finder information handle whose name left the cache follows "
             "held bytes of another spelling");
    TEST_int(utest_each_count_starts_its_own(0), 0,
             "a mount that writes nothing behind reads ahead and walks no "
             "gates");
    TEST_int(utest_each_count_starts_its_own(1), 0,
             "a mount that reads nothing ahead writes behind");
    TEST_int(utest_bytes_that_may_leave_end_with_a_failure(), 0,
             "bytes that may leave end with their fork's failure");
    TEST_int(utest_a_shutdown_notice_sends_each_file_once(), 0,
             "a shutdown notice sends what each file holds, once");
    TEST_int(utest_a_session_going_to_sleep_writes_through(), 0,
             "a write under the suspend's name goes through");
    TEST_int(utest_a_write_on_a_sleeping_session_fails(), 0,
             "a write on a sleeping session fails, the fork usable after");
    TEST_int(utest_a_quantum_that_cannot_leave_fails_its_write(), 0,
             "a quantum that cannot leave fails its write alone");
    TEST_int(utest_a_stat_shows_held_bytes("/file", 0), 0,
             "a stat with no record shows held bytes");
    TEST_int(utest_a_stat_shows_held_bytes("/FILE", 0), 0,
             "a stat under another spelling shows held bytes by node ID");
    TEST_int(utest_a_stat_shows_held_bytes("/file", 1), 0,
             "a stat shows no held bytes of a fork of another node ID");
    TEST_int(utest_a_stat_shows_every_returned_write(), 0,
             "no stat shows less than a write that had returned");
    TEST_int(utest_no_request_overtakes_bytes_that_cannot_leave(), 0,
             "no change by path overtakes bytes that cannot leave");
    TEST_int(utest_a_failed_write_leaves_none_of_its_bytes(), 0,
             "a failed write leaves none of its bytes held");
    TEST_int(utest_bytes_a_close_cannot_send_go_with_the_fork(0), 0,
             "a close beside another's reconnect lands the bytes at its end");
    TEST_int(utest_bytes_a_close_cannot_send_go_with_the_fork(1), 0,
             "a close beside another's failed reconnect lets the bytes go, "
             "with no attempt of its own");
    TEST_int(utest_a_failed_write_gives_no_length(), 0,
             "a write that does not leave gives its file no length");
    TEST_int(utest_finder_information_follows_a_fork_of_another_spelling(),
             0, "a Finder information write under another spelling follows "
             "held bytes");
    TEST_int(utest_a_server_copy_follows_held_bytes(), 0,
             "a copy on the server follows its source's held bytes");
    TEST_int(utest_two_forks_write_in_order(1, "/file"), 0,
             "an append through a second fork lands after the first's bytes");
    TEST_int(utest_two_forks_write_in_order(0, "/FILE"), 0,
             "a write through a fork of another spelling lands after the "
             "first's bytes");
    TEST_int(utest_a_suspend_sends_what_files_hold(), 0,
             "a suspend sends what the open files hold before FPZzzzz");
    TEST_int(utest_unmount_sends_before_it_closes(), 0,
             "an unmount lands each fork's bytes before its closes");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_HELD), 0,
             "a listing shows its page's length beside bytes held after it");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_LANDS), 0,
             "a listing shows its page's length beside bytes landed after it");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_AFTER_A_CUT), 0,
             "a listing shows its page's length beside a cut and held bytes");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_CUT_REFUSED), 0,
             "a listing shows its page's length beside a refused cut");
    TEST_int(utest_a_listing_beside_a_shorter_write(SHORTER_RESOURCE_CUT), 0,
             "a listing shows its page's length beside a resource fork's cut");
    TEST_int(utest_a_short_write_waits_out_another_reconnect(), 0,
             "a short write during another's reconnect waits in its send and "
             "lands with no later call");
    TEST_int(utest_a_held_run_leaves_in_the_new_quantum(0), 0,
             "a held run sent past a shrink leaves four pieces, two held, "
             "waiting for no reply");
    TEST_int(utest_a_held_run_leaves_in_the_new_quantum(1), 0,
             "a held run sent past a larger quantum leaves whole");
    TEST_int(utest_a_drain_over_three_forks_makes_one_attempt(), 0,
             "a drain over three forks whose first reconnect fails makes no "
             "second attempt");
    TEST_int(utest_a_close_after_a_failed_flush_makes_no_attempt(), 0,
             "a close after a FLUSH's failed reconnect makes no attempt, its "
             "close kept");
    TEST_int(utest_a_write_after_the_mark_lands_after_held_bytes(), 0,
             "a write under the suspend's name lands after the held bytes");
    TEST_int(utest_a_refused_fork_flushed_counts_at_the_unmount(), 0,
             "a refused fork flushed and left open counts at the unmount");
    TEST_int(utest_an_answered_fork_of_a_new_session_loses_nothing(), 0,
             "a fork answered before a new session loses nothing at its close "
             "or the unmount");
    TEST_int(utest_an_exchange_asks_a_node_id_the_cache_lacks(), 0,
             "an exchange asks a node ID the cache holds only under another "
             "spelling");
    TEST_int(utest_a_stat_beside_another_reconnect(BESIDE_CONNECTS), 0,
             "a stat beside another's reconnect that connects lands the bytes");
    TEST_int(utest_a_stat_beside_another_reconnect(BESIDE_FORGOTTEN), 0,
             "a stat beside another's failed reconnect, its record forgotten, "
             "answers EIO with no attempt");
    TEST_int(utest_a_stat_beside_another_reconnect(BESIDE_UNRECORDED), 0,
             "a stat with no record beside another's failed reconnect answers "
             "EIO with no attempt");
    TEST_int(utest_a_stat_beside_another_reconnect(BESIDE_RECORDED), 0,
             "a stat whose record holds beside another's failed reconnect "
             "shows the held bytes");
    TEST_int(utest_a_new_sessions_close_gives_the_window_back(), 0,
             "a close after a new session gives the fork's window back");
    TEST_int(utest_an_unmount_frees_a_lost_sessions_record(), 0,
             "an unmount counts and frees a lost session's record and window");
    TEST_int(utest_flagged_writes_wait_for_the_server(O_DSYNC), 0,
             "a write through a fork opened with O_DSYNC waits for the "
             "server");
#if O_DIRECT
    TEST_int(utest_flagged_writes_wait_for_the_server(O_DIRECT), 0,
             "a write through a fork opened with O_DIRECT waits for the "
             "server");
#endif
    TEST_int(utest_a_flagged_write_lands_held_bytes_first(), 0,
             "a write through an O_DSYNC fork lands another fork's held "
             "bytes first");
    TEST_int(utest_a_run_sent_in_pieces_takes_back_only_its_rest(), 0,
             "a write whose run leaves a piece in a smaller quantum and is "
             "refused the next takes back only what the run holds");
    TEST_int(utest_a_drain_sends_nothing_past_a_refusal(), 0,
             "a drain sends nothing past a refusal that a lost write follows");
    TEST_int(utest_a_drain_by_name_sends_nothing_past_a_refusal(), 0,
             "a stat's drain sends nothing past a refusal that a refused "
             "write follows");
    TEST_int(utest_a_refusal_gives_no_reply_up(), 0,
             "a refused write leaves the later writes' replies to be read");
    TEST_int(utest_finder_information_without_a_node_id_drains_by_name(), 0,
             "a Finder information write with no node ID drains by its "
             "name alone");
    TEST_int(utest_two_unnamed_forks_of_a_folder_show_their_own_lengths(), 0,
             "two forks an exchange left with no node ID show their own "
             "lengths");
    TEST_int(utest_a_flush_in_the_ends_gap_lands_on_the_next_connection(), 0,
             "a FLUSH waiting for a ring place through the end's gap lands "
             "on the next connection");
    TEST_int(utest_a_close_whose_flush_lost_a_write_makes_one_attempt(), 0,
             "a close whose FLUSH lost a write after a failed reconnect "
             "makes one attempt in all");
    TEST_int(utest_a_close_after_a_write_lost_a_write_makes_one_attempt(), 0,
             "a close after a write lost a write past a failed reconnect "
             "makes its one attempt");
    TEST_int(utest_a_drain_stopped_at_a_refusal_answers_eio(), 0,
             "an fsync whose drain stops at another fork's refusal answers "
             "EIO, its own bytes held");
    TEST_int(utest_a_flush_beside_a_new_session_answers_a_lost_write(), 0,
             "a FLUSH whose fork a new session forgets answers the write "
             "its connection's end lost");
    return test_tap_finish();
}
