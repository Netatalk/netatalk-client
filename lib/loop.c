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
 * @brief The event loop: the servers' and clients' descriptors and signals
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
#include <sys/resource.h>
#include <sys/time.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif

#include "afp_internal.h"
#include "compat.h"
#include "dsi.h"
#include "utils.h"

#define SIGNAL_TO_USE SIGUSR2
/* Define DEBUG_AFP_LOOP explicitly for verbose pselect/event-loop tracing. */

static unsigned char exit_program = 0;

static pthread_t ending_thread;
static int ending_thread_valid = 0;
static pthread_t main_thread;
static int main_thread_valid = 0;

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
    unsigned char idle = 0;
    __atomic_compare_exchange_n(&exit_program, &idle, 1, 0, __ATOMIC_ACQ_REL,
                                __ATOMIC_ACQUIRE);
}

/*!
 * @brief Note a signal the loop catches
 *
 * SIGINT and SIGTERM end the loop; the wake-up only interrupts its wait.
 *
 * @param[in] signum  the signal
 */
void termination_handler(int signum)
{
    switch (signum) {
    case SIGINT:
    case SIGTERM:
        exit_program = 2;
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

void signal_main_thread(void)
{
    /* Don't signal if we're already in the main thread - we're already awake! */
    if (main_thread_valid && pthread_equal(pthread_self(), main_thread)) {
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

    if (main_thread_valid) {
        int ret = pthread_kill(main_thread, SIGNAL_TO_USE);
#ifdef DEBUG_AFP_LOOP
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "signal_main_thread: pthread_kill returned %d", ret);
#else
        (void) ret;
#endif
    }
}

static int ending = 0;
void *just_end_it_now(void *ignore _U_)
{
    if (ending) {
        return NULL;
    }

    ending = 1;

    if (libafpclient->forced_ending_hook) {
        libafpclient->forced_ending_hook();
    }

    exit_program = 2;
    signal_main_thread();
    return NULL;
}

/*This is a hack to handle a problem where the first pthread_kill doesnt' work*/
static unsigned char firsttime = 0;

/*!
 * @brief Start the thread that ends the program, once
 */
static void start_ending_thread(void)
{
    if (ending_thread_valid) {
        return;
    }

    if (pthread_create(&ending_thread, NULL, just_end_it_now, NULL) == 0) {
        ending_thread_valid = 1;
    }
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

    if (!main_thread_valid || fd >= FD_SETSIZE) {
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
 * A newer connection keeps its descriptor and state. Waiting requests of this
 * or an older one fail with EIO even with no descriptor: nothing answers them.
 *
 * @param[in,out] s           the server
 * @param[in]     generation  the connection's generation
 */
static void disconnect_generation(struct afp_server *s,
                                  unsigned int generation)
{
    int saved_errno = errno;
    int fd = -1;
    afp_lock_server_list();

    if (afp_server_connection_generation(s) == generation) {
        fd = __atomic_exchange_n(&s->fd, -1, __ATOMIC_ACQ_REL);
    }

    afp_unlock_server_list();

    if (fd >= 0) {
        loop_close_descriptor(s, fd);
    }

    afpc_dsi_fail_request_queue(s, -EIO, generation);
    /* The connection of that generation ends disconnected; a removal, or
     * the next connection, keeps its own state. */
    afp_lock_server_list();

    if (afp_server_connection_generation(s) == generation &&
            (s->connect_state == SERVER_STATE_CONNECTED ||
             s->connect_state == SERVER_STATE_CONNECTING)) {
        __atomic_store_n(&s->connect_state, SERVER_STATE_DISCONNECTED,
                         __ATOMIC_RELEASE);
    }

    afp_unlock_server_list();
    errno = saved_errno;
}

/*!
 * @brief End a server's current connection, from any thread
 *
 * @param[in,out] s  the server
 */
void loop_disconnect(struct afp_server *s)
{
    disconnect_generation(s, afp_server_connection_generation(s));
}

/*!
 * @brief Receive from the first listed server whose descriptor is ready
 *
 * A server whose stream ends is disconnected and stays listed, so a later
 * request can reconnect it.
 *
 * @param[in]  set   the ready descriptors
 * @param[out] onfd  receives the address of the served server's descriptor
 * @returns 1 when a server was served, 0 when none was ready or its stream
 *          ended
 */
static int process_server_fds(fd_set *set, int **onfd)
{
    struct afp_server * s;
    int ret;
    /* Hold the server list lock while searching to prevent use-after-free.
     * A connection thread could call afp_server_remove() (freeing the server)
     * between our finding the server and calling afpc_dsi_recv() on it. */
    afp_lock_server_list();
    s  = get_server_base();

    for (; s; s = s->next) {
        if (s->next == s) {
            log_for_client(NULL, AFPFSD, LOG_WARNING, "Danger, recursive loop");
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
            afp_server_hold(s);
            afp_unlock_server_list();
            ret = afpc_dsi_recv(s);
            *onfd = &s->fd;

            if (ret == -1) {
                /* Server disconnected or error occurred */
                log_for_client(NULL, AFPFSD, LOG_INFO,
                               "Server fd=%d disconnected, cleaning up",
                               s->fd);
                /* A connect may already have made the next connection. */
                disconnect_generation(s, s->rx_generation);
                afp_server_release(s);
                /* Return 0 (not -1) to continue the main loop instead of exiting.
                 * The server is now disconnected and can be reconnected later if needed.
                 * Returning -1 here would cause the entire daemon to exit, breaking FUSE. */
                return 0;
            }

            afp_server_release(s);
            return 1;
        }
    }

    afp_unlock_server_list();
    return 0;
}

static void deal_with_server_signals(void)
{
    if (exit_program == 1) {
        start_ending_thread();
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
 * clients.
 *
 * @param[in] command_fd  the command socket, or -1
 * @returns -1 once the loop ends
 */
int afp_main_loop(int command_fd)
{
    fd_set ords, oeds;
    struct timespec tv;
    /* A wait that keeps failing is tried again after this */
    const struct timespec error_pause = { 0, 10000000L };
    int ret;
    int nfds;
    int fderrors = 0;
    sigset_t sigmask, orig_sigmask;
    struct sigaction wake;
    main_thread = pthread_self();
    main_thread_valid = 1;
    /* Every read and write waits for this thread: one step above other
     * programs, where the system lets its user take one. */
    (void) setpriority(PRIO_PROCESS, 0, getpriority(PRIO_PROCESS, 0) - 1);
#ifdef __APPLE__
    /* A class needs no right: this is the one above the default. */
    (void) pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
#endif
    pthread_mutex_lock(&rds_mutex);
    FD_ZERO(&rds);
    pthread_mutex_unlock(&rds_mutex);

    if (command_fd >= 0) {
        add_fd(command_fd);
    }

    sigemptyset(&sigmask);
    sigaddset(&sigmask, SIGNAL_TO_USE);
    sigprocmask(SIG_BLOCK, &sigmask, &orig_sigmask);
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
                           max_fd, active_fds, exit_program, fderrors);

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
        oeds = ords;

        if (loop_started) {
            tv.tv_sec = 30;
            tv.tv_nsec = 0;
        } else {
            tv.tv_sec = 0;
            tv.tv_nsec = 0;
        }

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

        /* Check exit conditions BEFORE pselect */
        if (exit_program == 2) {
            break;
        }

        /* The ending thread wakes the loop once it is done; until then the
         * loop serves no descriptor. */
        if (exit_program == 1) {
            start_ending_thread();
            FD_ZERO(&ords);
            FD_ZERO(&oeds);
            nfds = 0;
        }

#ifdef DEBUG_AFP_LOOP
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "afp_main_loop -- about to call pselect (max_fd=%d, timeout=%lds)",
                       max_fd, tv.tv_sec);
#endif
        /* pselect atomically unblocks signals (using orig_sigmask) only while waiting.
         * Do NOT unblock signals before pselect - that creates a race window! */
        ret = pselect(nfds, &ords, NULL, &oeds, &tv, &orig_sigmask);
#ifdef DEBUG_AFP_LOOP
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "afp_main_loop -- pselect returned ret=%d, errno=%d", ret, errno);
#endif

        /* Check exit conditions first after pselect returns */
        if (exit_program == 2) {
            break;
        }

        if (exit_program == 1) {
            start_ending_thread();
            continue;
        }

        /* Handle select errors with proper signal mask state */
        if (ret < 0) {
            if (errno == EINTR) {
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- pselect interrupted by signal (EINTR)");
#endif
                deal_with_server_signals();
                continue;
            }

            perror("afp_main_loop select");

            switch (errno) {
            case EBADF:
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- Bad file descriptor (max_fd=%d, error_count=%d/100)",
                               max_fd, fderrors + 1);
#endif

                if (rm_invalid_fds() > 0) {
                    fderrors = 0;
                    continue;
                }

                if (fderrors > 100) {
                    log_for_client(NULL, AFPFSD, LOG_ERR,
                                   "Too many fd errors (%d), exiting", fderrors + 1);
                    break;
                }

                fderrors++;
                continue;

            default:
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- select error (errno=%d: %s, ret=%d, max_fd=%d)",
                               errno, strerror(errno), ret, max_fd);
#endif
                nanosleep(&error_pause, NULL);
                continue;
            }

            continue;
        }

        fderrors = 0;

        if (ret == 0) {
            if (!loop_started) {
                pthread_mutex_lock(&loop_started_mutex);
                __atomic_store_n(&loop_started, 1, __ATOMIC_RELEASE);
                pthread_cond_broadcast(&loop_started_condition);
                pthread_mutex_unlock(&loop_started_mutex);

                if (libafpclient->loop_started) {
                    libafpclient->loop_started();
                }
            } else {
                /* Select timeout - send tickles to keep connections alive */
                afp_lock_server_list();

                for (struct afp_server *s = get_server_base(); s; s = s->next) {
                    if (s->connect_state == SERVER_STATE_CONNECTED && s->fd >= 0) {
#ifdef DEBUG_AFP_LOOP
                        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                                       "afp_main_loop -- Sending tickle to server %s (fd=%d, connected_for=%lds)",
                                       s->server_name_printable, s->fd,
                                       time(NULL) - s->connect_time);
#endif
                        afpc_dsi_sendtickle(s);
                    }
                }

                afp_unlock_server_list();
            }
        } else {
            int *onfd;
            fderrors = 0;

            /* Skip processing FDs if we're shutting down to avoid race conditions */
            if (exit_program >= 1) {
                continue;
            }

#ifdef DEBUG_AFP_LOOP
            log_for_client(NULL, AFPFSD, LOG_DEBUG,
                           "afp_main_loop -- calling process_server_fds");
#endif
            int server_result = process_server_fds(&ords, &onfd);
#ifdef DEBUG_AFP_LOOP
            log_for_client(NULL, AFPFSD, LOG_DEBUG,
                           "afp_main_loop -- process_server_fds returned %d", server_result);
#endif

            switch (server_result) {
            case -1:
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- Error from process_server_fds() (fd=%d, max_fd=%d)",
                               onfd ? *onfd : -1, max_fd);
#endif
                goto error;

            case 1:
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- Processed data from fd=%d successfully",
                               onfd ? *onfd : -1);
#endif
                continue;

            default:
                /* This handles the case where server_result is 0, meaning no
                 * server FDs were ready. We break to proceed with checking
                 * other file descriptors, like the client command socket. */
                break;
            }

            if (libafpclient->scan_extra_fds) {
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- calling scan_extra_fds");
#endif
                int scan_result = libafpclient->scan_extra_fds(
                                      command_fd, &ords, &nfds);
#ifdef DEBUG_AFP_LOOP
                log_for_client(NULL, AFPFSD, LOG_DEBUG,
                               "afp_main_loop -- scan_extra_fds returned %d (new_max_fd=%d)",
                               scan_result, max_fd);
#endif

                if (scan_result > 0) {
                    continue;
                }
            }
        }
    }

#ifdef DEBUG_AFP_LOOP
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "afp_main_loop -- Exiting main loop (exit_program=%d, ending_thread=%s)",
                   exit_program, ending_thread_valid ? "started" : "not started");
#endif
error:
    main_thread_valid = 0;
    pthread_mutex_lock(&rds_mutex);
    close_ended_descriptors();
    pthread_mutex_unlock(&rds_mutex);

    if (ending_thread_valid) {
        pthread_detach(ending_thread);
        ending_thread_valid = 0;
    }

    return -1;
}
