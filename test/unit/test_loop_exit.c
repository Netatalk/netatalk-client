/*
 * test_loop_exit.c: the event loop's ends, and the front end's turn in a pass
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit test of the event loop's ends, and the front end's turn in a pass
 */

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/dsi.h"
#include "lib/dsi_protocol.h"
#include "lib/utils.h"
#include "ring_helpers.h"
#include "tap.h"

/* glibc's default thread attributes can make a thread's start fail. */
#if defined(__GLIBC__) && SIZE_MAX > UINT32_MAX
#define THREAD_START_CAN_FAIL 1
#endif

/* Takes a descriptor out of the loop's set; only the front ends declare it */
void rm_fd_and_signal(int fd);

/* The library's lines at LOG_ERR */
static unsigned int error_lines;

/*!
 * @brief Drop a log line of the library, counting those at LOG_ERR
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  the line's level
 * @param[in] message   unused
 */
static void discard_log(void *priv, enum logtypes logtype, int loglevel,
                        const char *message)
{
    (void) priv;
    (void) logtype;
    (void) message;

    if (loglevel == LOG_ERR) {
        __atomic_add_fetch(&error_lines, 1, __ATOMIC_RELAXED);
    }
}

/*!
 * @brief The front end case's steps
 */
enum front_end_step {
    FRONT_END_ARMED,
    FRONT_END_HOLDING,
    FRONT_END_RELEASED,
    FRONT_END_SERVED,
};

/* The front end's descriptor, a pipe's read end in the loop's set, or -1 */
static int front_end_fd = -1;
static enum front_end_step front_end_at;
static pthread_mutex_t front_end_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t front_end_moved = PTHREAD_COND_INITIALIZER;

/*!
 * @brief Move the front end case on, and wake its waiters
 *
 * @param[in] step  the step it reaches
 */
static void front_end_move(enum front_end_step step)
{
    pthread_mutex_lock(&front_end_lock);
    front_end_at = step;
    pthread_cond_broadcast(&front_end_moved);
    pthread_mutex_unlock(&front_end_lock);
}

/*!
 * @brief Wait until the front end case has reached a step
 *
 * @param[in] step  the step
 */
static void front_end_await(enum front_end_step step)
{
    pthread_mutex_lock(&front_end_lock);

    while (front_end_at < step) {
        pthread_cond_wait(&front_end_moved, &front_end_lock);
    }

    pthread_mutex_unlock(&front_end_lock);
}

/*!
 * @brief Give the step the front end case has reached
 *
 * @returns the step
 */
static enum front_end_step front_end_reached(void)
{
    enum front_end_step step;
    pthread_mutex_lock(&front_end_lock);
    step = front_end_at;
    pthread_mutex_unlock(&front_end_lock);
    return step;
}

/*!
 * @brief The front end's scan, which moves the front end case on
 *
 * Only the scan moves the case on from ARMED or from RELEASED.
 *
 * @param[in] command_fd  unused
 * @param[in] set         the descriptors the pass found ready
 * @param[in] max_fd      unused
 * @returns 0
 */
static int scan_front_end(int command_fd, fd_set *set, int *max_fd)
{
    int fd = __atomic_load_n(&front_end_fd, __ATOMIC_ACQUIRE);
    enum front_end_step step;
    char byte;
    (void) command_fd;
    (void) max_fd;

    if (fd < 0 || !FD_ISSET(fd, set)) {
        return 0;
    }

    step = front_end_reached();

    if (step == FRONT_END_ARMED && read(fd, &byte, 1) == 1) {
        front_end_move(FRONT_END_HOLDING);
        front_end_await(FRONT_END_RELEASED);
    } else if (step == FRONT_END_RELEASED) {
        front_end_move(FRONT_END_SERVED);
    }

    return 0;
}

/*!
 * @brief Take a reply, and drain the front end's descriptor
 *
 * It runs on the loop's thread in the reply's pass, before that pass's scan.
 *
 * @param[in] server   unused
 * @param[in] buffer   unused
 * @param[in] size     unused
 * @param[in] context  unused
 * @returns 0, or -1 when the descriptor held no byte
 */
static int drain_front_end(struct afp_server *server, char *buffer,
                           unsigned int size, void *context)
{
    char byte;
    (void) server;
    (void) buffer;
    (void) size;
    (void) context;
    return read(__atomic_load_n(&front_end_fd, __ATOMIC_ACQUIRE), &byte, 1)
           == 1 ? 0 : -1;
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = discard_log,
    .scan_extra_fds = scan_front_end,
};

/*!
 * @brief A listed server's session with a fake server's listener
 */
struct listed {
    struct afp_fake_server fake;  /*!< the server's end, its knobs set */
    struct addrinfo address;      /*!< the listener's, which the server keeps */
    struct afp_server *server;    /*!< the listed server */
};

/*!
 * @brief Open a session on a listed server, its connection opening
 *
 * @param[in,out] s  the session, zeroed but for the fake server's knobs
 * @returns 0, or -1 with nothing left open
 */
static int listed_open(struct listed *s)
{
    if (afp_fake_server_listen(&s->fake) != 0) {
        return -1;
    }

    s->address.ai_family = AF_INET;
    s->address.ai_socktype = SOCK_STREAM;
    s->address.ai_protocol = IPPROTO_TCP;
    s->address.ai_addr = (struct sockaddr *) &s->fake.listen_addr;
    s->address.ai_addrlen = sizeof(s->fake.listen_addr);
    s->server = afp_server_init(&s->address);

    if (s->server != NULL && afp_server_connect(s->server, 0) == 0
            && afpc_dsi_opensession(s->server) == 0) {
        return 0;
    }

    if (s->server) {
        s->server->address = NULL;
        afp_server_remove(s->server);
    }

    afp_fake_server_stop_listening(&s->fake);
    return -1;
}

/*!
 * @brief Let a held answer go, remove the server and stop the listener
 *
 * @param[in,out] s  the session listed_open() opened
 */
static void listed_close(struct listed *s)
{
    afp_fake_server_release(&s->fake);
    s->server->address = NULL;
    afp_server_remove(s->server);
    afp_fake_server_stop_listening(&s->fake);
}

/*!
 * @brief A request sent from a thread of its own
 */
struct sender {
    struct afp_server *server;  /*!< the server it goes to */
    int result;                 /*!< the send's result */
};

/*!
 * @brief Send a request that the ended loop is to refuse
 *
 * One that leaves is given up, so the case goes on to its verdict.
 *
 * @param[in,out] arg  the struct sender, which receives the send's result
 * @returns NULL
 */
static void *send_request(void *arg)
{
    struct sender *sender = arg;
    struct dsi_call call;
    sender->result = ring_ask(sender->server, &call, afpGetVolParms,
                              DSI_REPLY_WAIT, NULL, NULL);

    if (sender->result == 0) {
        afpc_dsi_call_give_up(sender->server, &call);
    }

    return NULL;
}

/* The listed server the exit's hook asks */
static struct afp_server *hook_server;
/* The hook's answer, 1 until the hook has run */
static int hook_answer = 1;

/*!
 * @brief Wait in the exit's hook for an answer and for a held request's expiry
 *
 * Not logged in, the connection gives the expired request up with ETIMEDOUT.
 */
static void ask_from_the_hook(void)
{
    struct dsi_call call;
    int rc = ring_ask(hook_server, &call, afpGetVolParms, DSI_NO_LIMIT, NULL,
                      NULL);

    if (rc == 0) {
        rc = afpc_dsi_call_wait(hook_server, &call);
    }

    if (rc == 0) {
        rc = ring_ask(hook_server, &call, afpGetVolParms, 1, NULL, NULL);
    }

    if (rc == 0) {
        rc = afpc_dsi_call_wait(hook_server, &call) == ETIMEDOUT ? 0 : -1;
    }

    __atomic_store_n(&hook_answer, rc, __ATOMIC_RELEASE);
}

/*!
 * @brief While the exit's hook runs, the loop serves the servers and walks them
 *
 * Only the loop reads the hook's first answer, and the fake server holds its
 * second, whose 1 s wait only the walk's expiry ends.
 *
 * @param[in] loop  the loop's thread
 * @returns 0, or the number of the step that failed
 */
static int utest_exit_hook_is_answered(pthread_t loop)
{
    struct listed s;
    int ret = 0;
    memset(&s, 0, sizeof(s));
    s.fake.hold = afpGetVolParms;
    s.fake.hold_skip = 1;

    if (listed_open(&s) != 0) {
        return 1;
    }

    hook_server = s.server;
    quiet_client.forced_ending_hook = ask_from_the_hook;
    trigger_exit();
    signal_main_thread();
    pthread_join(loop, NULL);

    if (__atomic_load_n(&hook_answer, __ATOMIC_ACQUIRE) != 0) {
        ret = 2;
    }

    listed_close(&s);
    return ret;
}

#ifdef THREAD_START_CAN_FAIL
static int hook_ran;

/*!
 * @brief Note that the exit's hook has run
 */
static void note_the_hook(void)
{
    __atomic_store_n(&hook_ran, 1, __ATOMIC_RELEASE);
}

/*!
 * @brief An exit whose thread cannot start ends the loop with no hook
 *
 * A default stack larger than the address space fails every later thread's
 * start with no attributes, the exit's among them.
 *
 * @param[in] loop  the loop's thread
 * @returns 0, or the number of the step that failed
 */
static int utest_exit_whose_thread_cannot_start(pthread_t loop)
{
    pthread_attr_t huge;
    int ret = 0;
    quiet_client.forced_ending_hook = note_the_hook;

    if (pthread_attr_init(&huge) != 0) {
        return 1;
    }

    if (pthread_attr_setstacksize(&huge, SIZE_MAX / 2) != 0
            || pthread_setattr_default_np(&huge) != 0) {
        ret = 2;
    } else {
        trigger_exit();
        signal_main_thread();
        pthread_join(loop, NULL);

        if (__atomic_load_n(&hook_ran, __ATOMIC_ACQUIRE)) {
            ret = 3;
        } else if (__atomic_load_n(&error_lines, __ATOMIC_RELAXED) != 1) {
            ret = 4;
        }
    }

    pthread_attr_destroy(&huge);
    return ret;
}
#endif

/*!
 * @brief Run a case that ends the loop in a child, on a loop of its own
 *
 * A loop ends once per process. The child sends the case's result down a
 * pipe, which a leak checker's exit status cannot replace.
 *
 * @param[in] run  the case, given the child's loop thread
 * @returns the case's result, or -1 when the child gave none
 */
static int in_a_child(int (*run)(pthread_t loop))
{
    int verdict[2];
    int result = -1;
    ssize_t got;
    pid_t child;

    if (pipe(verdict) != 0) {
        return -1;
    }

    child = fork();

    if (child == 0) {
        pthread_t loop;
        close(verdict[0]);
        result = afp_main_quick_startup(&loop) == 0 ? run(loop) : -1;
        _exit(write(verdict[1], &result, sizeof(result))
              == (ssize_t) sizeof(result) ? EXIT_SUCCESS : EXIT_FAILURE);
    }

    close(verdict[1]);
    got = child > 0 ? read(verdict[0], &result, sizeof(result)) : -1;
    close(verdict[0]);

    if (child > 0) {
        waitpid(child, NULL, 0);
    }

    return got == (ssize_t) sizeof(result) ? result : -1;
}

/*!
 * @brief A pass that serves a server serves the front end's descriptor too
 *
 * The scan holds the loop's thread while a reply and a byte arrive, and the
 * reply's handler drains the byte: only the pass that finds both can see it.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_front_end_served_beside_a_reply(void)
{
    struct listed s;
    struct dsi_call held;
    struct dsi_call later;
    struct pollfd reply = { -1, POLLIN, 0 };
    int ends[2] = { -1, -1 };
    int asked;
    int rc;
    int ret = 0;
    memset(&s, 0, sizeof(s));
    s.fake.hold = afpZzzzz;

    if (listed_open(&s) != 0) {
        return 1;
    }

    asked = ring_ask(s.server, &held, afpZzzzz, DSI_NO_LIMIT,
                     drain_front_end, NULL) == 0;

    if (!asked || afp_fake_server_wait_held(&s.fake) != 0) {
        ret = 2;
    } else if (pipe(ends) != 0 || fcntl(ends[0], F_SETFL, O_NONBLOCK) != 0) {
        ret = 3;
    } else {
        __atomic_store_n(&front_end_fd, ends[0], __ATOMIC_RELEASE);
        add_fd_and_signal(ends[0]);

        if (write(ends[1], "a", 1) != 1) {
            ret = 4;
        }
    }

    if (ret == 0) {
        front_end_await(FRONT_END_HOLDING);
        afp_fake_server_release(&s.fake);
        reply.fd = __atomic_load_n(&s.server->fd, __ATOMIC_ACQUIRE);

        if (reply.fd < 0 || poll(&reply, 1, -1) != 1
                || !(reply.revents & POLLIN) || write(ends[1], "b", 1) != 1) {
            ret = 5;
        }

        front_end_move(FRONT_END_RELEASED);
    }

    if (ret == 0 && afpc_dsi_call_wait(s.server, &held) != 0) {
        ret = 6;
    } else if (ret == 0) {
        /* The next answer comes in a later pass: the scan has run by then. */
        rc = ring_ask(s.server, &later, afpGetVolParms, DSI_REPLY_WAIT, NULL,
                      NULL);

        if (rc != 0 || afpc_dsi_call_wait(s.server, &later) != 0) {
            ret = 7;
        }
    } else if (asked) {
        /* A failed step may leave the request out; the end frees its call. */
        loop_disconnect(s.server);
        afpc_dsi_call_wait(s.server, &held);
    }

    if (ret == 0 && front_end_reached() != FRONT_END_SERVED) {
        ret = 8;
    }

    if (ends[0] >= 0) {
        rm_fd_and_signal(ends[0]);
        __atomic_store_n(&front_end_fd, -1, __ATOMIC_RELEASE);
        close(ends[0]);
        close(ends[1]);
    }

    listed_close(&s);
    return ret;
}

/*!
 * @brief A termination signal on another thread ends the loop
 *
 * The listed connection is opening, and the fake server holds its request
 * with no limit: nothing but the signal's handler wakes the loop.
 *
 * @param[in] loop  the loop's thread
 * @returns 0, or the number of the step that failed
 */
static int utest_termination_on_another_thread_ends_the_loop(pthread_t loop)
{
    struct listed listed;
    struct afp_fake_server unlisted;
    struct sender held;
    struct dsi_call waiting;
    struct dsi_call later;
    pthread_t sending;
    sigset_t term;
    int asked;
    int started = 0;
    int sends = 0;
    int raised = 0;
    int rc;
    int ret = 0;
    memset(&listed, 0, sizeof(listed));
    memset(&unlisted, 0, sizeof(unlisted));
    memset(&held, 0, sizeof(held));
    listed.fake.hold = afpZzzzz;

    if (listed_open(&listed) != 0) {
        return 1;
    }

    asked = ring_ask(listed.server, &waiting, afpZzzzz, DSI_NO_LIMIT, NULL,
                     NULL) == 0;

    if (!asked || afp_fake_server_wait_held(&listed.fake) != 0) {
        ret = 2;
    } else if (afp_fake_server_start(&unlisted) != 0) {
        ret = 3;
    } else {
        started = 1;
        held.server = unlisted.server;
        /* Another sender's frame is being written on each connection. */
        pthread_mutex_lock(&unlisted.server->send_mutex);
        pthread_mutex_lock(&listed.server->send_mutex);
        sends = pthread_create(&sending, NULL, send_request, &held) == 0;

        if (sends) {
            /* The send has passed its first test, and holds a place. */
            ring_await_reserved(unlisted.server, 1);
        }

        sigemptyset(&term);
        sigaddset(&term, SIGTERM);

        if (!sends) {
            ret = 4;
        } else if (pthread_sigmask(SIG_UNBLOCK, &term, NULL) != 0
                   || raise(SIGTERM) != 0) {
            ret = 5;
        } else {
            raised = 1;

            /* The end fails the request after the loop's ended mark, then
             * waits at the wire lock while the loop still runs elsewhere. */
            if (afpc_dsi_call_wait(listed.server, &waiting) != -EIO) {
                ret = 6;
            } else if (!loop_runs_elsewhere() || !loop_has_ended()) {
                ret = 7;
            }
        }

        pthread_mutex_unlock(&listed.server->send_mutex);
    }

    if (raised) {
        pthread_join(loop, NULL);
    } else if (asked) {
        /* A failed step leaves the loop running; the end frees the call. */
        loop_disconnect(listed.server);
        afpc_dsi_call_wait(listed.server, &waiting);
    }

    if (started) {
        pthread_mutex_unlock(&unlisted.server->send_mutex);

        if (sends) {
            pthread_join(sending, NULL);
        }
    }

    if (raised) {
        rc = ring_ask(unlisted.server, &later, afpGetVolParms,
                      DSI_REPLY_WAIT, NULL, NULL);

        /* One that leaves is given up, so the case goes on to its verdict. */
        if (rc == 0) {
            afpc_dsi_call_give_up(unlisted.server, &later);
        }

        if (ret == 0 && held.result != AFP_NEVER_LEFT) {
            ret = 8;
        } else if (ret == 0 && rc != AFP_NEVER_LEFT) {
            ret = 9;
        } else if (ret == 0
                   && ring_ask(unlisted.server, NULL, afpGetVolParms,
                               DSI_REPLY_WAIT, NULL, NULL) != AFP_NEVER_LEFT) {
            ret = 10;
        }
    }

    if (started) {
        afp_fake_server_stop(&unlisted);
    }

    if (ret == 0 && afp_fake_server_received(&unlisted, afpGetVolParms) != 0) {
        ret = 11;
    }

    listed_close(&listed);
    return ret;
}

/*!
 * @brief Check the event loop's ends, and the front end's turn in a pass
 *
 * @param[in] argc  argument count
 * @param[in] argv  --tap for TAP output
 * @returns EXIT_SUCCESS, or EXIT_FAILURE at the first failed check
 */
int main(int argc, char **argv)
{
    sigset_t blocked;
    pthread_t loop;
    test_tap_init(argc, argv);
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    /* Every thread started from here on blocks SIGTERM and SIGUSR2, the
     * loop's wake, which only the mask the loop gives pselect() lets in. */
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGTERM);
    sigaddset(&blocked, SIGUSR2);
    TEST_int(pthread_sigmask(SIG_BLOCK, &blocked, NULL), 0,
             "SIGTERM and SIGUSR2 are blocked before the loop starts");
    /* Each child forks while this process has no other thread. */
    TEST_int(in_a_child(utest_exit_hook_is_answered), 0,
             "while the exit's hook runs, the loop serves the servers and "
             "walks its connections");
#ifdef THREAD_START_CAN_FAIL
    TEST_int(in_a_child(utest_exit_whose_thread_cannot_start), 0,
             "an exit whose thread cannot start ends the loop with no hook, "
             "and logs it");
#endif
    TEST_int(afp_main_quick_startup(&loop), 0, "the event loop starts");
    TEST_int(utest_front_end_served_beside_a_reply(), 0,
             "a pass that serves a server serves the front end's descriptor "
             "too");
    TEST_int(utest_termination_on_another_thread_ends_the_loop(loop), 0,
             "a termination signal on another thread ends the loop, fails "
             "its waiting request with EIO while the loop still runs, and "
             "no send leaves after it, not even one held across it");
    return test_tap_finish();
}
