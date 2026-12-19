/*
 *  loop.c
 *
 *  Copyright (C) 2007 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2025-2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief The event loop: descriptors, signals, connection expiries and tickles
 *
 * The event loop of libafpclient, one thread beside the DSI layer.
 * Lane: DSI.
 * Northbound: the DSI layer, and the front end for its own descriptors.
 * Southbound: the servers' TCP connections.
 */

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/time.h>

#include "afp_internal.h"
#include "compat.h"
#include "dsi.h"
#include "utils.h"

#define SIGNAL_TO_USE SIGUSR2
/* Define DEBUG_AFP_LOOP explicitly for verbose pselect/event-loop tracing. */

/* 1 while the exit's hook runs, 2 to end the loop; a signal handler sets 2 */
static int exit_program = 0;

static pthread_t ending_thread;
static int ending_thread_valid = 0;
/* Read only once an acquire load of main_thread_valid gives 1 */
static pthread_t main_thread;
static int main_thread_valid = 0;
/* Set at the loop's one exit, before it ends the connections */
static int loop_ended = 0;

static int loop_started = 0;
static pthread_cond_t loop_started_condition = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t loop_started_mutex = PTHREAD_MUTEX_INITIALIZER;


/*!
 * @brief Ask the loop to end, unless its ending has gone further
 *
 * The ending thread raises the state to 2 once it has run, so a later
 * request leaves it there: lowered to 1, the loop would wait on a thread
 * that has ended.
 */
void trigger_exit(void)
{
    int idle = 0;
    __atomic_compare_exchange_n(&exit_program, &idle, 1, 0, __ATOMIC_ACQ_REL,
                                __ATOMIC_ACQUIRE);
}

/*!
 * @brief Note a signal the loop catches
 *
 * SIGINT and SIGTERM end the loop and wake its thread, even from that thread,
 * which signal_main_thread() skips. The wake-up only interrupts the wait.
 *
 * @param[in] signum  the signal
 */
void termination_handler(int signum)
{
    switch (signum) {
    case SIGINT:
    case SIGTERM:
        __atomic_store_n(&exit_program, 2, __ATOMIC_RELEASE);

        if (__atomic_load_n(&main_thread_valid, __ATOMIC_ACQUIRE)) {
            pthread_kill(__atomic_load_n(&main_thread, __ATOMIC_RELAXED),
                         SIGNAL_TO_USE);
        }

        break;

    default:
        break;
    }
}

#define max(a,b) (((a)>(b)) ? (a) : (b))

/* The loop's descriptors and one past the highest, which every thread that
 * ends a command or a connection changes */
static fd_set rds;
static int max_fd = 0;
static pthread_mutex_t rds_mutex = PTHREAD_MUTEX_INITIALIZER;
/* Ended connections' descriptors, under rds_mutex, for the loop to close
 * between two passes: a number the loop's receive loaded stays its own */
static fd_set closing;
static int closing_count = 0;

/*!
 * @brief Close the descriptors left for the loop to close
 *
 * The caller holds rds_mutex.
 */
static void close_ended_descriptors(void)
{
    for (int fd = 0; closing_count > 0 && fd < FD_SETSIZE; fd++) {
        if (FD_ISSET(fd, &closing)) {
            FD_CLR(fd, &closing);
            closing_count--;
            close(fd);
        }
    }
}

/*!
 * @brief Put a descriptor in the loop's set
 *
 * @param[in] fd  the descriptor
 */
static void add_fd(int fd)
{
    pthread_mutex_lock(&rds_mutex);
    FD_SET(fd, &rds);

    if ((fd + 1) > max_fd) {
        max_fd = fd + 1;
    }

    pthread_mutex_unlock(&rds_mutex);
}

/*!
 * @brief Take a descriptor out of the loop's set
 *
 * The bound drops to one past the highest descriptor left, 0 for an empty
 * set.
 *
 * @param[in] fd  the descriptor
 */
static void rm_fd(int fd)
{
    pthread_mutex_lock(&rds_mutex);
    FD_CLR(fd, &rds);

    while (max_fd > 0 && !FD_ISSET(max_fd - 1, &rds)) {
        max_fd--;
    }

    pthread_mutex_unlock(&rds_mutex);
}

/*!
 * @brief Take the descriptors that are closed out of the loop's set
 *
 * @returns how many it took out
 */
static int rm_invalid_fds(void)
{
    int removed = 0;
    int old_max_fd;
    fd_set set;
    pthread_mutex_lock(&rds_mutex);
    set = rds;
    old_max_fd = max_fd;
    pthread_mutex_unlock(&rds_mutex);

    for (int fd = 0; fd < old_max_fd; fd++) {
        if (!FD_ISSET(fd, &set)) {
            continue;
        }

        if (fcntl(fd, F_GETFD) == -1 && errno == EBADF) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "afp_main_loop -- removing invalid fd %d from poll set",
                           fd);
            rm_fd(fd);
            removed++;
        }
    }

    return removed;
}

/*!
 * @brief Wake the loop's thread, unless the caller is that thread
 */
void signal_main_thread(void)
{
    pthread_t loop;
    int ret;

    if (!__atomic_load_n(&main_thread_valid, __ATOMIC_ACQUIRE)) {
        return;
    }

    loop = __atomic_load_n(&main_thread, __ATOMIC_RELAXED);

    /* Don't signal if we're already in the main thread - we're already awake! */
    if (pthread_equal(pthread_self(), loop)) {
#ifdef DEBUG_AFP_LOOP
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "signal_main_thread: already in main thread, skipping signal");
#endif
        return;
    }

#ifdef DEBUG_AFP_LOOP
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "signal_main_thread: sending signal to main thread");
#endif
    ret = pthread_kill(loop, SIGNAL_TO_USE);
#ifdef DEBUG_AFP_LOOP
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "signal_main_thread: pthread_kill returned %d", ret);
#else
    (void) ret;
#endif
}

static int ending = 0;
/* Set once, before the loop's end that the exit's hook made */
static int hook_returned = 0;

/*!
 * @brief Run the front end's exit hook once, then end the loop
 *
 * @param[in] ignore  unused
 * @returns NULL
 */
void *just_end_it_now(void *ignore _U_)
{
    if (ending) {
        return NULL;
    }

    ending = 1;

    if (libafpclient->forced_ending_hook) {
        libafpclient->forced_ending_hook();
    }

    __atomic_store_n(&hook_returned, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&exit_program, 2, __ATOMIC_RELEASE);
    signal_main_thread();
    return NULL;
}

/*!
 * @brief Whether the loop's end came from the exit's hook, once it returned
 *
 * @returns 1 where it did, 0 for a loop a signal ended
 */
int loop_hook_returned(void)
{
    return __atomic_load_n(&hook_returned, __ATOMIC_ACQUIRE);
}

/*This is a hack to handle a problem where the first pthread_kill doesnt' work*/
static unsigned char firsttime = 0;

/*!
 * @brief Start the thread that runs the exit's hook, once
 */
static void start_ending_thread(void)
{
    if (ending_thread_valid) {
        return;
    }

    if (pthread_create(&ending_thread, NULL, just_end_it_now, NULL) == 0) {
        ending_thread_valid = 1;
        return;
    }

    log_for_client(NULL, AFPFSD, LOG_ERR,
                   "The exit could not start its thread; the loop ends without it");
    __atomic_store_n(&exit_program, 2, __ATOMIC_RELEASE);
}

/*!
 * @brief Read the loop's exit state, starting the exit's thread at 1
 *
 * @returns 0 to run on, 1 while the exit's hook runs, 2 to end the loop
 */
static int exit_state(void)
{
    if (__atomic_load_n(&exit_program, __ATOMIC_ACQUIRE) == 1) {
        start_ending_thread();
    }

    return __atomic_load_n(&exit_program, __ATOMIC_ACQUIRE);
}

void add_fd_and_signal(int fd)
{
#ifdef DEBUG_AFP_LOOP
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "add_fd_and_signal: adding fd=%d, max_fd before=%d", fd, max_fd);
#endif
    add_fd(fd);
#ifdef DEBUG_AFP_LOOP
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "add_fd_and_signal: FD_ISSET(%d, &rds)=%d, max_fd after=%d",
                   fd, FD_ISSET(fd, &rds), max_fd);
#endif
    signal_main_thread();

    if (!firsttime) {
        firsttime = 1;
#ifdef DEBUG_AFP_LOOP
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "add_fd_and_signal: sending second signal (firsttime)");
#endif
        signal_main_thread();
    }

#ifdef DEBUG_AFP_LOOP
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "add_fd_and_signal: done for fd=%d", fd);
#endif
}

void rm_fd_and_signal(int fd)
{
    rm_fd(fd);
    signal_main_thread();
}

/*!
 * @brief Close a descriptor taken from a server's connection
 *
 * Its callers call it as soon as they take the descriptor, which a peer's
 * close may have made ready: it leaves the loop's set, so no pass of the
 * loop but the one under way sees it with no server holding it. It is shut,
 * and closed once a sender's frame on it ends; a running loop closes it, so
 * a receive that loaded it reads the end, not the next connection's bytes.
 *
 * @param[in,out] s   the server the descriptor was taken from
 * @param[in]     fd  the descriptor
 */
void loop_close_descriptor(struct afp_server *s, int fd)
{
    rm_fd_and_signal(fd);
    afpc_dsi_end_sends(s, fd);

    if (!__atomic_load_n(&main_thread_valid, __ATOMIC_ACQUIRE)) {
        close(fd);
        return;
    }

    pthread_mutex_lock(&rds_mutex);
    FD_SET(fd, &closing);
    closing_count++;
    pthread_mutex_unlock(&rds_mutex);
    signal_main_thread();
}

/*!
 * @brief End a server's connection of a generation, from any thread
 *
 * Waiting requests of that generation or an older one fail with the error; a
 * newer connection keeps its descriptor and state. Nests no lock, keeps errno.
 *
 * @param[in,out] s           the server
 * @param[in]     generation  the connection's generation
 * @param[in]     error       -EIO, or ETIMEDOUT at the expiry
 */
void loop_end_generation(struct afp_server *s, unsigned int generation,
                         int error)
{
    int saved_errno = errno;
    int fd = -1;
    int replaced = 0;
    int wakes;
    afpc_dsi_end_ring(s, generation, error);
    afpc_point(AFPC_POINT_END_RING, s);
    afp_lock_server_list();

    if (afp_server_connection_generation(s) == generation) {
        fd = __atomic_exchange_n(&s->fd, -1, __ATOMIC_ACQ_REL);
    }

    afp_unlock_server_list();

    if (fd >= 0) {
        afpc_point(AFPC_POINT_END_DESCRIPTOR, s);
        loop_close_descriptor(s, fd);
    }

    /* The connection of that generation ends disconnected; a removal, or
     * the next connection, keeps its own state. */
    afp_lock_server_list();

    if (afp_server_connection_generation(s) == generation &&
            (s->connect_state == SERVER_STATE_CONNECTED ||
             s->connect_state == SERVER_STATE_CONNECTING)) {
        replaced = s->connect_state;
        __atomic_store_n(&s->connect_state, SERVER_STATE_DISCONNECTED,
                         __ATOMIC_RELEASE);
    }

    afp_unlock_server_list();
    afpc_point(AFPC_POINT_END_WAKE, s);
    /* A connecting connection's reconnect wakes its waiters at its end. */
    wakes = replaced == SERVER_STATE_CONNECTED;

    if (wakes) {
        afp_server_wake_waiters();
    }

    afpc_point(wakes ? AFPC_POINT_END_WOKE : AFPC_POINT_END_QUIET, s);
    errno = saved_errno;
}

/*!
 * @brief End a server's current connection, from any thread
 *
 * @param[in,out] s  the server
 */
void loop_disconnect(struct afp_server *s)
{
    loop_end_generation(s, afp_server_connection_generation(s), -EIO);
}

/*!
 * @brief Whether the loop has reached its exit
 *
 * From then on no request leaves, and the exit ends every connection.
 *
 * @returns 1 once the loop has ended, 0 before
 */
int loop_has_ended(void)
{
    return __atomic_load_n(&loop_ended, __ATOMIC_ACQUIRE);
}

/*!
 * @brief Whether the loop runs on a thread other than the caller's
 *
 * Only the loop reads a connection's end: its own thread must not wait for one.
 *
 * @returns 1, or 0 on the loop's thread or with no loop running
 */
int loop_runs_elsewhere(void)
{
    return __atomic_load_n(&main_thread_valid, __ATOMIC_ACQUIRE)
           && !pthread_equal(pthread_self(),
                             __atomic_load_n(&main_thread, __ATOMIC_RELAXED));
}

/*!
 * @brief Receive from every listed server whose descriptor is ready
 *
 * A server whose stream ends is disconnected and stays listed, so a later
 * request can reconnect it.
 *
 * @param[in,out] set  the ready descriptors
 */
static void process_server_fds(fd_set *set)
{
    struct afp_server * s;

    while (1) {
        /* The lock keeps afp_server_remove() on a connection thread from
         * freeing a server during the search. */
        afp_lock_server_list();
        s  = get_server_base();

        for (; s; s = s->next) {
            if (s->next == s) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Danger, recursive loop");
            }

            /* Skip disconnected/suspended servers.
             * CONNECTING servers need DSI processing during handshake. */
            if (s->connect_state != SERVER_STATE_CONNECTED &&
                    s->connect_state != SERVER_STATE_CONNECTING) {
                continue;
            }

            int fd = __atomic_load_n(&s->fd, __ATOMIC_ACQUIRE);

            if (fd >= 0 && FD_ISSET(fd, set)) {
                /* Take a reference before releasing the lock so the server
                 * cannot be freed while we call afpc_dsi_recv(). */
                FD_CLR(fd, set);
                afp_server_hold(s);
                break;
            }
        }

        afp_unlock_server_list();

        if (!s) {
            break;
        }

        if (afpc_dsi_recv(s) == -1) {
            /* Server disconnected or error occurred */
            log_for_client(NULL, AFPFSD, LOG_INFO,
                           "Server fd=%d disconnected, cleaning up",
                           __atomic_load_n(&s->fd, __ATOMIC_ACQUIRE));
            /* A connect may already have made the next connection. */
            loop_end_generation(s, s->rx_generation, -EIO);
        }

        afp_server_release(s);
    }
}

/*!
 * @brief Put the CONNECTED and CONNECTING servers' descriptors in a set
 *
 * @param[out] set  receives the descriptors
 * @returns one past the highest descriptor, 0 for none
 */
static int server_descriptors(fd_set *set)
{
    int nfds = 0;
    FD_ZERO(set);
    afp_lock_server_list();

    for (struct afp_server *s = get_server_base(); s; s = s->next) {
        int fd = __atomic_load_n(&s->fd, __ATOMIC_ACQUIRE);

        if ((s->connect_state == SERVER_STATE_CONNECTED
                || s->connect_state == SERVER_STATE_CONNECTING)
                && fd >= 0) {
            FD_SET(fd, set);
            nfds = max(nfds, fd + 1);
        }
    }

    afp_unlock_server_list();
    return nfds;
}

/*!
 * @brief Give a CLOCK_MONOTONIC time in nanoseconds
 *
 * @param[in] t  the time
 * @returns its nanoseconds
 */
static int64_t nanoseconds(const struct timespec *t)
{
    return (int64_t) t->tv_sec * 1000000000 + t->tv_nsec;
}

/*!
 * @brief Act on a connection's passed deadline, under the server-list lock
 *
 * The DSI layer logs the give-up or the end, as it names the request.
 *
 * @param[in,out] s      the server
 * @param[in]     state  its connection state, read under the lock
 * @param[in,out] w      its watch, read again after a give-up
 * @returns 1 when it let the server-list lock go, 0 while it holds it
 */
static int expire(struct afp_server *s, int state, struct dsi_watch *w)
{
    if (state == SERVER_STATE_CONNECTING && w->called) {
        if (afpc_dsi_give_up_head(s, w->generation, w->turn)) {
            afpc_dsi_watch(s, w);
        }

        return 0;
    }

    afp_server_hold(s);
    afp_unlock_server_list();
    loop_end_generation(s, w->generation, ETIMEDOUT);
    afp_server_release(s);
    return 1;
}

/*!
 * @brief Act on the connections' passed deadlines and due tickles, up to an end
 *
 * @param[out] timeout  receives the time to the nearest deadline or tickle
 * @returns 1 when a deadline or a tickle is due, 0 for none, or -1 once a
 *          connection has ended, which let the server-list lock go
 */
static int walk_once(struct timespec *timeout)
{
    struct timespec now;
    int64_t nearest = 0;
    int due = 0;
    clock_gettime(CLOCK_MONOTONIC, &now);
    afp_lock_server_list();

    for (struct afp_server *s = get_server_base(); s; s = s->next) {
        int state = s->connect_state;
        struct dsi_watch w;
        struct timespec tickle;

        if (state != SERVER_STATE_CONNECTED
                && state != SERVER_STATE_CONNECTING) {
            continue;
        }

        afpc_dsi_watch(s, &w);

        if (w.due && nanoseconds(&w.deadline) <= nanoseconds(&now)
                && expire(s, state, &w)) {
            return -1;
        }

        if (w.due && (!due || nanoseconds(&w.deadline) < nearest)) {
            nearest = nanoseconds(&w.deadline);
            due = 1;
        }

        if (state != SERVER_STATE_CONNECTED || !w.live || w.half_closed) {
            continue;
        }

        tickle.tv_sec = (time_t)(w.last_frame + DSI_TICKLE_WAIT);
        tickle.tv_nsec = 0;

        if (nanoseconds(&tickle) <= nanoseconds(&now)) {
            afpc_dsi_sendtickle(s);
            tickle.tv_sec = now.tv_sec + DSI_TICKLE_WAIT;
        }

        if (!due || nanoseconds(&tickle) < nearest) {
            nearest = nanoseconds(&tickle);
            due = 1;
        }
    }

    afp_unlock_server_list();

    if (due) {
        int64_t left = max(nearest - nanoseconds(&now), 0);
        timeout->tv_sec = (time_t)(left / 1000000000);
        timeout->tv_nsec = (long)(left % 1000000000);
    }

    return due;
}

/*!
 * @brief Act on the connections' passed deadlines and due tickles
 *
 * After an end the walk restarts from the list's head, where the ended
 * connection has no deadline.
 *
 * @param[out] timeout  receives the time to the nearest deadline or tickle
 * @returns 1 when a deadline or a tickle is due, 0 for none
 */
static int walk_servers(struct timespec *timeout)
{
    int due;

    do {
        due = walk_once(timeout);
    } while (due < 0);

    return due;
}

/*!
 * @brief End every listed connection whose generation has not ended
 */
static void end_all_connections(void)
{
    struct afp_server *s;

    while (1) {
        unsigned int generation = 0;
        afp_lock_server_list();

        for (s = get_server_base(); s; s = s->next) {
            struct dsi_watch w;
            afpc_dsi_watch(s, &w);

            if (w.live) {
                generation = w.generation;
                afp_server_hold(s);
                break;
            }
        }

        afp_unlock_server_list();

        if (!s) {
            break;
        }

        loop_end_generation(s, generation, -EIO);
        afp_server_release(s);
    }
}

/*!
 * @brief Wait until the event loop has started
 */
void afp_wait_for_started_loop(void)
{
    /* The loop sets the flag once and never clears it, so a request after
     * the start reads it without the lock. */
    if (__atomic_load_n(&loop_started, __ATOMIC_ACQUIRE)) {
        return;
    }

    pthread_mutex_lock(&loop_started_mutex);

    while (!loop_started) {
        pthread_cond_wait(&loop_started_condition, &loop_started_mutex);
    }

    pthread_mutex_unlock(&loop_started_mutex);
}

static void *afp_main_quick_startup_thread(void *other _U_)
{
    afp_main_loop(-1);
    return NULL;
}


/*!
 * @brief Start the loop on a thread of its own, and return once it runs
 *
 * The loop's start clears its descriptor set: the replies of a connection
 * made before it would go unread.
 *
 * @param[out] thread  receives the loop's thread, or NULL
 * @returns 0, or -1 when the thread cannot start
 */
int afp_main_quick_startup(pthread_t *thread)
{
    pthread_t loop_thread;

    if (pthread_create(&loop_thread, NULL, afp_main_quick_startup_thread,
                       NULL) != 0) {
        return -1;
    }

    if (thread) {
        memcpy(thread, &loop_thread, sizeof(pthread_t));
    }

    afp_wait_for_started_loop();
    return 0;
}


/*!
 * @brief Run the event loop until the program ends
 *
 * Reads every server's replies and, given a command socket, serves its
 * clients; at its end no request leaves, and every listed connection ends.
 *
 * @param[in] command_fd  the command socket, or -1
 * @returns -1 once the loop ends
 */
int afp_main_loop(int command_fd)
{
    fd_set ords, oeds;
    /* The first pass times out at once: its timeout marks the loop started */
    struct timespec tv = { 0, 0 };
    int timed = 1;
    /* A wait that keeps failing is tried again after this */
    const struct timespec error_pause = { 0, 10000000L };
    int ret;
    int err;
    int nfds;
    int fderrors = 0;
    int exiting;
    sigset_t sigmask, orig_sigmask;
    struct sigaction wake;
    __atomic_store_n(&main_thread, pthread_self(), __ATOMIC_RELAXED);
    __atomic_store_n(&main_thread_valid, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&rds_mutex);
    FD_ZERO(&rds);
    pthread_mutex_unlock(&rds_mutex);

    if (command_fd >= 0) {
        add_fd(command_fd);
    }

    sigemptyset(&sigmask);
    sigaddset(&sigmask, SIGNAL_TO_USE);
    sigprocmask(SIG_BLOCK, &sigmask, &orig_sigmask);
    /* pselect() takes the wake-up even where the caller's thread blocked it,
     * as with no timeout the wake-up is the loop's only one. */
    sigdelset(&orig_sigmask, SIGNAL_TO_USE);
    /* signal() on illumos and Solaris resets a handler on delivery, so a
     * second wake-up close behind the first would end the process. */
    memset(&wake, 0, sizeof(wake));
    wake.sa_handler = termination_handler;
    wake.sa_flags = SA_RESTART;
    sigemptyset(&wake.sa_mask);
    sigaction(SIGNAL_TO_USE, &wake, NULL);
    signal(SIGTERM, termination_handler);
    signal(SIGINT, termination_handler);
#ifdef DEBUG_AFP_LOOP
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "afp_main_loop -- Starting main loop (command_fd=%d, max_fd=%d, loop_started=%d)",
                   command_fd, max_fd, loop_started);
#endif

    while (1) {
#ifdef DEBUG_AFP_LOOP
        {
            int active_fds = 0;

            for (int i = 0; i < max_fd; i++)
            {
                if (FD_ISSET(i, &rds)) {
                    active_fds++;
                }
            }

            log_for_client(NULL, AFPFSD, LOG_DEBUG,
                           "afp_main_loop -- TOP OF LOOP (max_fd=%d, active_fds=%d)", max_fd, active_fds);
            log_for_client(NULL, AFPFSD, LOG_DEBUG,
                           "afp_main_loop -- Loop iteration (max_fd=%d, active_fds=%d, exit_state=%d, fderrors=%d)",
                           max_fd, active_fds,
                           __atomic_load_n(&exit_program, __ATOMIC_ACQUIRE),
                           fderrors);

            for (int j = 0; j < 16; j++) if (FD_ISSET(j, &rds))
                {
                    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                                   "afp_main_loop -- FD %d is set", j);
                }
        }
#endif
        pthread_mutex_lock(&rds_mutex);
        close_ended_descriptors();
        ords = rds;
        nfds = max_fd;
        pthread_mutex_unlock(&rds_mutex);
#ifdef DEBUG_AFP_LOOP
        {
            int connected_servers = 0, total_servers = 0;

            for (struct afp_server *s = get_server_base(); s; s = s->next) {
                total_servers++;

                if (s->connect_state == SERVER_STATE_CONNECTED ||
                        s->connect_state == SERVER_STATE_CONNECTING) {
                    connected_servers++;
                }
            }

            log_for_client(NULL, AFPFSD, LOG_DEBUG,
                           "afp_main_loop -- pselect (timeout=%lds, servers=%d/%d connected, max_fd=%d)",
                           tv.tv_sec, connected_servers, total_servers, max_fd);
        }
#endif
        exiting = exit_state();

        /* Check exit conditions BEFORE pselect */
        if (exiting == 2) {
            break;
        }

        /* While the exit's hook runs, the front end's descriptors wait. */
        if (exiting == 1) {
            nfds = server_descriptors(&ords);
        }

        oeds = ords;
#ifdef DEBUG_AFP_LOOP
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "afp_main_loop -- about to call pselect (max_fd=%d, timeout=%lds)",
                       max_fd, tv.tv_sec);
#endif
        /* pselect atomically unblocks signals (using orig_sigmask) only while waiting.
         * Do NOT unblock signals before pselect - that creates a race window! */
        ret = pselect(nfds, &ords, NULL, &oeds, timed ? &tv : NULL,
                      &orig_sigmask);
        err = errno;
#ifdef DEBUG_AFP_LOOP
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "afp_main_loop -- pselect returned ret=%d, errno=%d", ret, err);
#endif
        exiting = exit_state();

        /* Check exit conditions first after pselect returns */
        if (exiting == 2) {
            break;
        }

        /* Handle select errors with proper signal mask state */
        if (ret < 0 && err != EINTR) {
            perror("afp_main_loop select");

            switch (err) {
            case EBADF:
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- Bad file descriptor (max_fd=%d, error_count=%d/100)",
                               max_fd, fderrors + 1);
#endif

                if (rm_invalid_fds() > 0) {
                    fderrors = 0;
                    break;
                }

                if (fderrors > 100) {
                    log_for_client(NULL, AFPFSD, LOG_ERR,
                                   "Too many fd errors (%d), exiting", fderrors + 1);
                    break;
                }

                fderrors++;
                break;

            default:
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- select error (errno=%d: %s, ret=%d, max_fd=%d)",
                               err, strerror(err), ret, max_fd);
#endif
                nanosleep(&error_pause, NULL);
                break;
            }
        } else if (ret == 0) {
            fderrors = 0;

            if (!loop_started) {
                pthread_mutex_lock(&loop_started_mutex);
                __atomic_store_n(&loop_started, 1, __ATOMIC_RELEASE);
                pthread_cond_broadcast(&loop_started_condition);
                pthread_mutex_unlock(&loop_started_mutex);

                if (libafpclient->loop_started) {
                    libafpclient->loop_started();
                }
            }
        } else if (ret > 0) {
            fderrors = 0;
#ifdef DEBUG_AFP_LOOP
            log_for_client(NULL, AFPFSD, LOG_DEBUG,
                           "afp_main_loop -- calling process_server_fds");
#endif
            process_server_fds(&ords);

            if (exiting != 1 && libafpclient->scan_extra_fds) {
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- calling scan_extra_fds");
#endif
                libafpclient->scan_extra_fds(command_fd, &ords, &nfds);
            }
        }

        timed = walk_servers(&tv);

        if (!loop_started) {
            timed = 1;
            tv.tv_sec = 0;
            tv.tv_nsec = 0;
        }
    }

#ifdef DEBUG_AFP_LOOP
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "afp_main_loop -- Exiting main loop (exit_program=%d, ending_thread=%s)",
                   __atomic_load_n(&exit_program, __ATOMIC_ACQUIRE),
                   ending_thread_valid ? "started" : "not started");
#endif
    __atomic_store_n(&loop_ended, 1, __ATOMIC_RELEASE);
    end_all_connections();
    __atomic_store_n(&main_thread_valid, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&rds_mutex);
    close_ended_descriptors();
    pthread_mutex_unlock(&rds_mutex);

    if (ending_thread_valid) {
        pthread_detach(ending_thread);
        ending_thread_valid = 0;
    }

    return -1;
}
