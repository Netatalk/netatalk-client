/*
 *  daemon_client.c
 *
 *  Copyright (C) 2008 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief afpsld's client connections: pool, hand-over, answers and heartbeats
 *
 * Part of afpsld: its client connections.
 * Lane: control.
 * Northbound: libafpsl, over a UNIX socket.
 * Southbound: the command handlers of commands.c.
 */

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#include "lib/afp_internal.h"
#include "lib/client.h"
#include "lib/codepage.h"
#include "lib/compat.h"
#include "lib/mapping.h"
#include "lib/uam_registry.h"
#include "lib/utils.h"

#include "commands.h"
#include "daemon.h"
#include "daemon_client.h"
#include "stateless_ipc.h"

static struct daemon_client client_pool[DAEMON_NUM_CLIENTS];

/* Used to protect the pool searching, creation and deletion */
pthread_mutex_t client_pool_mutex = PTHREAD_MUTEX_INITIALIZER;

static void reset_client_request(struct daemon_client *c)
{
    if (!c) {
        return;
    }

    free(c->complete_packet);
    c->complete_packet = NULL;
    c->completed_packet_size = 0;
    c->incoming_header_size = 0;
}

int remove_client(struct daemon_client **toremove)
{
    int ret = 0;

    if ((toremove == NULL) || (*toremove == NULL)) {
        return -1;
    }

    pthread_mutex_lock(&client_pool_mutex);

    /* Go find the client */
    for (int i = 0; i < DAEMON_NUM_CLIENTS; i++) {
        if (*toremove == &client_pool[i]) {
            /* Destroy mutexes before marking as unused */
            pthread_mutex_destroy(&client_pool[i].command_string_mutex);
            pthread_mutex_destroy(&client_pool[i].processing_mutex);
            reset_client_request(&client_pool[i]);
            client_pool[i].used = 0;
            /* Note: processing_thread is created DETACHED (PTHREAD_CREATE_DETACHED)
             * in process_command(), so we cannot and should not try to join it.
             * Detached threads clean up automatically when they finish. */
            goto done;
        }
    }

    ret = -1;
done:
    pthread_mutex_unlock(&client_pool_mutex);
    return ret;
}

void remove_all_clients(void)
{
    pthread_mutex_lock(&client_pool_mutex);

    for (int i = 0; i < DAEMON_NUM_CLIENTS; i++) {
        if (client_pool[i].used) {
            pthread_mutex_destroy(&client_pool[i].command_string_mutex);
            pthread_mutex_destroy(&client_pool[i].processing_mutex);
            reset_client_request(&client_pool[i]);
        }

        client_pool[i].used = 0;
    }

    pthread_mutex_unlock(&client_pool_mutex);
}


int continue_client_connection(struct daemon_client * c)
{
    if (c->toremove) {
        c->pending = 0;
        remove_client(&c);
        return 0;
    }

    reset_client_request(c);
    add_fd_and_signal(c->fd);
    return 0;
}

/*!
 * @brief End a client's connection and free its slot
 *
 * The slot is free before the connection closes, so an exit the client
 * sends once it has seen the close does not count it.
 *
 * @param[in,out] c  the client
 * @returns 0, or -1 for no client
 */
int close_client_connection(struct daemon_client * c)
{
    int fd;

    if ((!c) || (c->fd == 0)) {
        return -1;
    }

    fd = c->fd;
    reset_client_request(c);
    rm_fd_and_signal(fd);
    remove_client(&c);
    close(fd);
    return 0;
}

/* Set once the last client's exit has counted the clients: a connection the
 * listener accepts after it is turned away */
static int pool_closed;

/*!
 * @brief Take a connection the listener accepted into the client pool
 *
 * @param[in] fd  the connection
 * @returns 0, -1 when every slot is taken, or -2 once the last client's exit
 *          has closed the pool
 */
static int add_client(int fd)
{
    struct daemon_client * c;
    pthread_mutex_lock(&client_pool_mutex);

    if (pool_closed) {
        pthread_mutex_unlock(&client_pool_mutex);
        return -2;
    }

    for (int i = 0; i < DAEMON_NUM_CLIENTS; i++) {
        c = &client_pool[i];

        if (c->used == 0) {
            goto found;
        }
    }

    pthread_mutex_unlock(&client_pool_mutex);
    return -1;
found:
    memset(c, 0, sizeof(*c));
    pthread_mutex_init(&c->command_string_mutex, NULL);
    pthread_mutex_init(&c->processing_mutex, NULL);
    c->fd = fd;
    c->used = 1;
    pthread_mutex_unlock(&client_pool_mutex);
    return 0;
}

/* Returns:
 * 0: Should continue
 * -1: Done with fd
 *
 */

static int process_client_fds(fd_set * set, int max_fd _U_,
                              struct daemon_client **found)
{
    struct daemon_client * c;
    int ret;
    *found = NULL;
    pthread_mutex_lock(&client_pool_mutex);

    for (int i = 0; i < DAEMON_NUM_CLIENTS; i++) {
        c = &client_pool[i];

        if ((c->used) && (FD_ISSET(c->fd, set))) {
            goto found;
        }
    }

    /* We never found it */
    pthread_mutex_unlock(&client_pool_mutex);
    return 0;
found:
    pthread_mutex_unlock(&client_pool_mutex);

    if (found) {
        *found = c;
    }

    ret = process_command(c);

    if (ret == 0) {
        return 0;
    }

    if (ret < 0) {
        return -1;
    }

    return 1;
}

/*!
 * @brief Accept a connection on the listener, or read from the client whose
 *        connection is ready
 *
 * @param[in]     command_fd  the listener
 * @param[in,out] set         the ready descriptors; a client's leaves it once
 *                            read
 * @param[in,out] max_fd      one past the highest descriptor to watch
 * @returns 0 after an accept, a refused one among them, 1 while a client's
 *          request is partly read, or -1 once its command has started or
 *          the client has gone
 */
int daemon_scan_extra_fds(int command_fd, fd_set * set, int *max_fd)
{
    struct sockaddr_un new_addr;
    socklen_t new_len = sizeof(struct sockaddr_un);
    struct daemon_client * found;
    int ret;

    if (FD_ISSET(command_fd, set)) {
        int new_fd = accept(command_fd, (struct sockaddr *) &new_addr, &new_len);

        if (new_fd >= 0) {
            ret = add_client(new_fd);

            /* A pool the last client's exit closed turns the client away
             * quietly: its hello fails, and it starts the next daemon. */
            if (ret == -1) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Client pool full (%d), rejecting connection",
                               DAEMON_NUM_CLIENTS);
            }

            if (ret < 0) {
                close(new_fd);
                return 0;
            }

            /* A client that stops mid-request or mid-answer fails its read or
             * write, where it would hold its server's lock while the
             * session's other clients wait on heartbeats. */
            struct timeval silence = { .tv_sec = AFPSL_IPC_SILENCE_SECONDS };
            setsockopt(new_fd, SOL_SOCKET, SO_RCVTIMEO, &silence,
                       sizeof(silence));
            setsockopt(new_fd, SOL_SOCKET, SO_SNDTIMEO, &silence,
                       sizeof(silence));
            add_fd_and_signal(new_fd);

            if ((new_fd + 1) > *max_fd) {
                *max_fd = new_fd + 1;
            }
        }

        return 0;
    }

    ret = process_client_fds(set, *max_fd, &found);

    switch (ret) {
    case 2: /* continue reading */
    case 0: /* clear it and continue */
        if (found) {
            FD_CLR(found->fd, set);
        }

        return -1;

    case -1: /* we're done with found->fd */
        if (found) {
            rm_fd_and_signal(found->fd);
            close(found->fd);
            remove_client(&found);
        }

        return -1;

    case 1: /* handled */
        return 1;

    default:
        /* unknown fd */
        sleep(10);
        return -1;
    }
}

/*!
 * @brief Send a client its command's answer, the log text and its footer, in
 *        one frame from the answer's own buffer
 *
 * @param[in,out] c     the client, whose log text the frame carries
 * @param[in]     len   bytes of the answer, its header first
 * @param[in]     data  the answer, whose header's length the frame's replaces
 * @returns 0, or -1 where the answer is malformed or its send fails
 */
int send_command(struct daemon_client *c, unsigned int len, const char *data)
{
    struct afpsl_ipc_response_header header;
    struct afpsl_ipc_log_footer footer;
    char log[sizeof(c->outgoing_string)];
    struct iovec iov[4];
    struct msghdr msg = { .msg_iov = iov, .msg_iovlen = 4 };
    size_t response_len;
    size_t log_len;
    ssize_t ret;

    if (!c || !data || len < sizeof(header)) {
        return -1;
    }

    pthread_mutex_lock(&c->command_string_mutex);
    log_len = c->outgoing_string_len;

    if (log_len > sizeof(c->outgoing_string) || log_len > UINT32_MAX
            || log_len > UINT_MAX - sizeof(footer)
            || len > UINT_MAX - log_len - sizeof(footer)) {
        pthread_mutex_unlock(&c->command_string_mutex);
        return -1;
    }

    memcpy(log, c->outgoing_string, log_len);
    pthread_mutex_unlock(&c->command_string_mutex);
    response_len = len + log_len + sizeof(footer);
    footer.magic = AFPSL_IPC_LOG_MAGIC;
    footer.log_len = (uint32_t) log_len;
    memcpy(&header, data, sizeof(header));
    header.len = (unsigned int) response_len;
    iov[0] = (struct iovec) {
        .iov_base = (void *) &header, .iov_len = sizeof(header)
    };
    iov[1] = (struct iovec) {
        .iov_base = (void *)(data + sizeof(header)), //NOSONAR c:S859: the send only reads the answer
        .iov_len = len - sizeof(header)
    };
    iov[2] = (struct iovec) {
        .iov_base = log, .iov_len = log_len
    };
    iov[3] = (struct iovec) {
        .iov_base = (void *) &footer, .iov_len = sizeof(footer)
    };
    /* A heartbeat on its way ends before the answer starts, and none
     * follows it. */
    pthread_mutex_lock(&client_pool_mutex);
    c->working = 0;
    pthread_mutex_unlock(&client_pool_mutex);

    while (msg.msg_iovlen > 0) {
        ret = sendmsg(c->fd, &msg, 0);

        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }

            log_for_client((void *) c, AFPFSD, LOG_ERR,
                           "Failed to write response to client: %s",
                           strerror(errno));
            return -1;
        }

        if (ret == 0) {
            log_for_client((void *) c, AFPFSD, LOG_ERR,
                           "Short write sending response to client");
            return -1;
        }

        afpc_msg_advance(&msg, (size_t) ret);
    }

    return 0;
}

/*!
 * @brief Count a client's command as running, so that its client gets the
 *        heartbeats its hello asked for until the answer
 *
 * @param[in,out] c  the client, whose command thread has started
 */
void daemon_client_command_started(struct daemon_client *c)
{
    pthread_mutex_lock(&client_pool_mutex);
    c->working = c->heartbeat;
    pthread_mutex_unlock(&client_pool_mutex);
}

/*!
 * @brief Tell each client whose command runs that it still does
 *
 * A send never waits. A frame the socket takes in part ends the connection,
 * as the rest of it would garble the answer.
 */
static void send_heartbeats(void)
{
    struct {
        struct afpsl_ipc_response_header header;
        struct afpsl_ipc_log_footer footer;
    } frame;
    struct daemon_client *c;
    ssize_t ret;
    memset(&frame, 0, sizeof(frame));
    frame.header.result = AFPSL_IPC_RESULT_WORKING;
    frame.header.len = sizeof(frame);
    frame.footer.magic = AFPSL_IPC_LOG_MAGIC;
    pthread_mutex_lock(&client_pool_mutex);

    for (int i = 0; i < DAEMON_NUM_CLIENTS; i++) {
        c = &client_pool[i];

        if (!c->used || !c->working) {
            continue;
        }

        ret = send(c->fd, &frame, sizeof(frame), MSG_DONTWAIT);

        if (ret >= 0 && (size_t) ret < sizeof(frame)) {
            shutdown(c->fd, SHUT_RDWR);
            c->working = 0;
        }
    }

    pthread_mutex_unlock(&client_pool_mutex);
}

/*!
 * @brief Send the heartbeats every AFPSL_IPC_HEARTBEAT_SECONDS
 *
 * @param[in] arg  unused
 * @returns NULL once a sleep fails other than by a signal
 */
static void *heartbeat_thread(void *arg)
{
    struct timespec interval = { .tv_sec = AFPSL_IPC_HEARTBEAT_SECONDS };
    (void) arg;

    while (nanosleep(&interval, NULL) == 0 || errno == EINTR) {
        send_heartbeats();
    }

    return NULL;
}

/*!
 * @brief Start the thread that sends the heartbeats of running commands
 *
 * @returns 0, or -1 when the thread cannot start
 */
int daemon_client_start_heartbeats(void)
{
    pthread_attr_t attr;
    pthread_t thread;
    int ret;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    ret = pthread_create(&thread, &attr, heartbeat_thread, NULL);
    pthread_attr_destroy(&attr);
    return ret == 0 ? 0 : -1;
}

/*!
 * @brief Say whether an exit's client is the daemon's last, which closes the
 *        pool to the connections the listener accepts after
 *
 * Exits run one at a time, so the last one counts itself alone.
 *
 * @returns 1 for the last client, or 0
 */
int daemon_client_last_exit(void)
{
    int count = 0;
    int last;
    pthread_mutex_lock(&client_pool_mutex);

    for (int i = 0; i < DAEMON_NUM_CLIENTS; i++) {
        if (client_pool[i].used) {
            count++;
        }
    }

    last = count == 1;
    pool_closed = last;
    pthread_mutex_unlock(&client_pool_mutex);
    return last;
}
