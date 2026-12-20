/*
 * test_finish.c: a call's finish, run by the thread that ends the call
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of a call's finish, run by the thread that ends the call:
 *        none for a given-up call, a failed write or an arm beside a connect
 */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/dsi.h"
#include "lib/dsi_call.h"
#include "lib/midlevel.h"
#include "lib/testpoint.h"
#include "ring_helpers.h"
#include "tap.h"

/*! @brief A call with a finish, and what its finish saw */
struct finished {
    struct dsi_call call;
    struct afp_server *server;
    pthread_mutex_t lock;
    pthread_cond_t ran;
    unsigned int runs;
    pthread_t thread;   /*!< the thread the finish ran on */
    int lock_free;      /*!< whether the state lock was free in the finish */
    int result;         /*!< the call's result, as the finish read it */
};

/*! @brief A mid level ask with a finish, and what its finish saw */
struct asked {
    struct ml_ask ask;
    pthread_t thread;   /*!< the thread the finish ran on */
    int result;         /*!< the call's result, as the finish read it */
    unsigned int runs;  /*!< by atomics */
};

/* The fill hook's act: none, the ring's end, or the end and a shutdown */
#define FILL_NOTHING 0
#define FILL_ENDS 1
#define FILL_FAILS 2
static int fill_mode;

/*!
 * @brief Swallow the library's log lines, which would land in the TAP stream
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  unused
 * @param[in] message   unused
 */
static void quiet_log(void *priv, enum logtypes logtype, int loglevel,
                      const char *message)
{
    (void) priv;
    (void) logtype;
    (void) loglevel;
    (void) message;
}

static struct libafpclient quiet_client = {
    .log_for_client = quiet_log,
};

/*!
 * @brief Make a call's record and its finish's state
 *
 * @param[out] f       the record
 * @param[in]  server  the server the call goes to
 */
static void finished_init(struct finished *f, struct afp_server *server)
{
    memset(f, 0, sizeof(*f));
    f->server = server;
    pthread_mutex_init(&f->lock, NULL);
    pthread_cond_init(&f->ran, NULL);
}

/*!
 * @brief The finish: read the result, test the state lock, count the run
 *
 * @param[in,out] owner  the struct finished
 */
static void record_finish(void *owner)
{
    struct finished *f = owner;
    int result = afpc_dsi_call_wait(f->server, &f->call);
    int lock_free = pthread_mutex_trylock(&f->server->ring.lock) == 0;

    if (lock_free) {
        pthread_mutex_unlock(&f->server->ring.lock);
    }

    pthread_mutex_lock(&f->lock);
    f->runs++;
    f->thread = pthread_self();
    f->lock_free = lock_free;
    f->result = result;
    pthread_cond_broadcast(&f->ran);
    pthread_mutex_unlock(&f->lock);
}

/*!
 * @brief Wait for a finish's run, at most the fake server's dead wait
 *
 * @param[in,out] f  the record
 * @returns the runs so far
 */
static unsigned int await_finish(struct finished *f)
{
    struct timespec until;
    unsigned int runs;
    int waited = 0;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&f->lock);

    while (f->runs == 0 && waited == 0) {
        waited = pthread_cond_timedwait(&f->ran, &f->lock, &until);
    }

    runs = f->runs;
    pthread_mutex_unlock(&f->lock);
    return runs;
}

/*!
 * @brief The runs of a finish so far
 *
 * @param[in,out] f  the record
 * @returns them
 */
static unsigned int finish_runs(struct finished *f)
{
    unsigned int runs;
    pthread_mutex_lock(&f->lock);
    runs = f->runs;
    pthread_mutex_unlock(&f->lock);
    return runs;
}

/*!
 * @brief The ask's finish: read the result, note the thread, count the run
 *
 * @param[in,out] owner  the struct asked
 */
static void count_finish(void *owner)
{
    struct asked *a = owner;
    a->result = afp_call_wait(&a->ask.call);
    a->thread = pthread_self();
    __atomic_add_fetch(&a->runs, 1, __ATOMIC_RELEASE);
}

/*!
 * @brief After a slot's fill, end the ring and fail the write, as the case asks
 *
 * Runs under the wire lock: it takes the state lock alone.
 *
 * @param[in] point   the point reached
 * @param[in] object  the server at AFPC_POINT_SEND_FILLED
 * @returns 0
 */
static int fill_hook(enum afpc_point point, void *object)
{
    struct afp_server *server = object;
    int mode;

    if (point != AFPC_POINT_SEND_FILLED
            || (mode = __atomic_exchange_n(&fill_mode, FILL_NOTHING,
                                           __ATOMIC_ACQ_REL)) == FILL_NOTHING) {
        return 0;
    }

    afpc_dsi_end_ring(server, afp_server_connection_generation(server), -EIO);

    if (mode == FILL_FAILS) {
        shutdown(__atomic_load_n(&server->fd, __ATOMIC_ACQUIRE), SHUT_RDWR);
    }

    return 0;
}

/*!
 * @brief A finish armed before the reply runs once at it, on the loop's
 *        thread, with the state lock free
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_finish_runs_at_the_reply(void)
{
    struct afp_fake_server fake;
    struct finished f;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpZzzzz;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f, fake.server);

    if (ring_ask(fake.server, &f.call, afpZzzzz, DSI_NO_LIMIT, NULL, NULL)
            != 0 || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else if (afpc_dsi_call_arm_finish(fake.server, &f.call, record_finish,
                                        &f) != 0 || finish_runs(&f) != 0) {
        ret = 3;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && await_finish(&f) != 1) {
        ret = 4;
    } else if (ret == 0 && (pthread_equal(f.thread, pthread_self())
                            || !f.lock_free || f.result != 0)) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);
    return ret == 0 && finish_runs(&f) != 1 ? 6 : ret;
}

/*!
 * @brief A finish armed after the reply runs at once, on the arming thread
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_finish_of_a_done_call_runs_on_the_sender(void)
{
    struct afp_fake_server fake;
    struct finished f;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f, fake.server);

    if (ring_ask(fake.server, &f.call, afpZzzzz, DSI_NO_LIMIT, NULL, NULL)
            != 0) {
        ret = 2;
    } else {
        (void) afpc_dsi_call_wait(fake.server, &f.call);

        if (afpc_dsi_call_arm_finish(fake.server, &f.call, record_finish, &f)
                != 0) {
            ret = 3;
        } else if (finish_runs(&f) != 1
                   || !pthread_equal(f.thread, pthread_self())) {
            ret = 4;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief An arm beside a connect is refused, the call left to its sender's wait
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_arm_beside_a_connect_is_refused(void)
{
    struct afp_fake_server fake;
    struct finished f;
    int state;
    int rc = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpZzzzz;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f, fake.server);

    if (ring_ask(fake.server, &f.call, afpZzzzz, DSI_NO_LIMIT, NULL, NULL)
            != 0 || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else {
        state = __atomic_exchange_n(&fake.server->connect_state,
                                    SERVER_STATE_CONNECTING,
                                    __ATOMIC_ACQ_REL);
        rc = afpc_dsi_call_arm_finish(fake.server, &f.call, record_finish,
                                      &f);
        __atomic_store_n(&fake.server->connect_state, state,
                         __ATOMIC_RELEASE);

        if (rc != -EAGAIN) {
            ret = 3;
        }
    }

    afp_fake_server_release(&fake);

    if (ret != 2 && afpc_dsi_call_wait(fake.server, &f.call) != 0
            && ret == 0) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);
    return ret == 0 && finish_runs(&f) != 0 ? 5 : ret;
}

/*!
 * @brief A finish armed before a connection's end runs once at the end, on
 *        the ending thread, with the end's result
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_finish_runs_at_the_connections_end(void)
{
    struct afp_fake_server fake;
    struct finished f;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpZzzzz;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f, fake.server);

    if (ring_ask(fake.server, &f.call, afpZzzzz, DSI_NO_LIMIT, NULL, NULL)
            != 0 || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else if (afpc_dsi_call_arm_finish(fake.server, &f.call, record_finish,
                                        &f) != 0) {
        ret = 3;
    } else {
        afpc_dsi_end_ring(fake.server,
                          afp_server_connection_generation(fake.server),
                          -EIO);

        if (finish_runs(&f) != 1 || !pthread_equal(f.thread, pthread_self())
                || f.result != -EIO || !f.lock_free) {
            ret = 4;
        }
    }

    afp_fake_server_release(&fake);
    afp_fake_server_stop(&fake);
    return ret == 0 && finish_runs(&f) != 1 ? 5 : ret;
}

/*!
 * @brief A call given up before its arm runs no finish at its reply
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_given_up_call_runs_no_finish(void)
{
    struct afp_fake_server fake;
    struct finished f;
    struct finished later;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpZzzzz;

    if (afp_fake_server_start(&fake) != 0) {
        return 1;
    }

    finished_init(&f, fake.server);
    finished_init(&later, fake.server);

    if (ring_ask(fake.server, &f.call, afpZzzzz, DSI_NO_LIMIT, NULL, NULL)
            != 0 || afp_fake_server_wait_held(&fake) != 0) {
        ret = 2;
    } else {
        afpc_dsi_call_give_up(fake.server, &f.call);
        /* The arm is the probe; no product path arms a call it gave up. */
        (void) afpc_dsi_call_arm_finish(fake.server, &f.call, record_finish,
                                        &f);
    }

    afp_fake_server_release(&fake);

    /* A later call's answer comes after the given-up one's. */
    if (ret == 0
            && (ring_ask(fake.server, &later.call, afpGetVolParms,
                         DSI_NO_LIMIT, NULL, NULL) != 0
                || afpc_dsi_call_wait(fake.server, &later.call) != 0)) {
        ret = 3;
    }

    afp_fake_server_stop(&fake);
    return ret == 0 && finish_runs(&f) != 0 ? 4 : ret;
}

/*!
 * @brief Ask a statfs with a finish while the hook at its slot's fill acts
 *
 * @param[in]  mode  FILL_ENDS or FILL_FAILS, the hook's act
 * @param[out] a     the ask, and what its finish saw
 * @returns the request's answers: its finish's runs, and its caller's one
 *          where the ask armed none; -1 where the fake server did not start
 */
static int answers_of_a_filled_ask(int mode, struct asked *a)
{
    struct afp_fake_server fake;
    int rc;
    memset(&fake, 0, sizeof(fake));
    memset(a, 0, sizeof(*a));

    if (afp_fake_server_start(&fake) != 0) {
        return -1;
    }

    __atomic_store_n(&fill_mode, mode, __ATOMIC_RELEASE);
    rc = ml_statfs_ask(&fake.volume, &a->ask, count_finish, a);
    afp_fake_server_stop(&fake);

    if (rc != ML_ASK_ARMED && rc != -EIO) {
        printf("# the ask answered %d\n", rc);
    }

    return (rc == ML_ASK_ARMED ? 0 : 1)
           + (int) __atomic_load_n(&a->runs, __ATOMIC_ACQUIRE);
}

/*!
 * @brief An ask whose ring ends between its slot's fill and write is answered
 *        once: by its finish on the sender, or by its caller at a failed write
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_end_between_the_fill_and_the_write(void)
{
    struct asked a;

    if (answers_of_a_filled_ask(FILL_ENDS, &a) != 1 || a.runs != 1
            || !pthread_equal(a.thread, pthread_self()) || a.result != -EIO) {
        return 1;
    }

    if (answers_of_a_filled_ask(FILL_FAILS, &a) != 1 || a.runs != 0
            || a.ask.call.dsi.result != AFP_NEVER_LEFT) {
        return 2;
    }

    return 0;
}

/*!
 * @brief Run the finish's cases as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    afpc_set_test_point(fill_hook);
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_finish_runs_at_the_reply(), 0,
             "a finish armed before the reply runs once at it, on the loop's "
             "thread, the state lock free");
    TEST_int(utest_finish_of_a_done_call_runs_on_the_sender(), 0,
             "a finish armed after the reply runs at once on the sender");
    TEST_int(utest_arm_beside_a_connect_is_refused(), 0,
             "an arm on a connection that is not connected is refused");
    TEST_int(utest_finish_runs_at_the_connections_end(), 0,
             "a finish runs once at a connection's end, on the ending "
             "thread");
    TEST_int(utest_given_up_call_runs_no_finish(), 0,
             "a call given up before its arm runs no finish");
    TEST_int(utest_end_between_the_fill_and_the_write(), 0,
             "between a slot's fill and its write, an ask with a finish is "
             "answered once: by its finish at once on the sender where the "
             "write completes, by its caller where it fails");
    return test_tap_finish();
}
