/*
 *  daemon.c
 *
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2025 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief The FUSE manager daemon and a mount's daemon
 *
 * The top of afpfsd, the FUSE front end: the manager and a mount's daemon.
 * Lane: control.
 * Northbound: the command line of client.c, over a UNIX socket.
 * Southbound: libafpclient's event loop, which a mount's daemon runs.
 */

#ifdef HAVE_LIBBSD
#include <bsd/string.h>
#endif

#include <sys/param.h>
#ifndef __linux__
#include <sys/mount.h>
#endif
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#include <fuse.h>
#include <glob.h>

#include "lib/afp_internal.h"
#include "lib/utils.h"
#include "common/daemon_socket.h"

#include "commands.h"
#include "daemon.h"
#include "fuse_ipc.h"

static int debug_mode = 0;
static char commandfilename[PATH_MAX];
static int current_log_method = LOG_METHOD_SYSLOG;
static int current_log_level = LOG_NOTICE;
static int command_fd_global = -1;

/* Forward declarations */
void close_commands(int command_fd);
static void reap_children(void);

static void wake_signal_handler(int signum)
{
    (void)signum;
}

static int install_fuse_wake_signal_handler(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = wake_signal_handler;
    sigemptyset(&sa.sa_mask);
    return sigaction(SIGPIPE, &sa, NULL);
}

int get_debug_mode(void)
{
    return debug_mode;
}

void fuse_stop_listener(void)
{
    /* Unlink only once: a replacement daemon may already own this path
     * when the main loop completes its shutdown. The command thread and the
     * FUSE thread can stop it at once, and one takes the descriptor. */
    int fd = __atomic_exchange_n(&command_fd_global, -1, __ATOMIC_ACQ_REL);

    if (fd >= 0) {
        close_commands(fd);
        rm_fd_and_signal(fd);
    }
}

/*!
 * @brief Stop the listener and unmount every connected server's volumes
 *
 * Each server stays held: an unmount, here or on a mount's own thread, can
 * log its session out and remove it.
 */
void fuse_forced_ending_hook(void)
{
    struct afp_volume * volume;
    struct afp_server **held;
    size_t count;
    /* Close and unlink the command listener socket before unmounting */
    fuse_stop_listener();
    held = afp_server_hold_listed(&count);

    if (held == NULL) {
        return;
    }

    for (size_t n = 0; n < count; n++) {
        struct afp_server *s = held[n];

        if (__atomic_load_n(&s->connect_state, __ATOMIC_ACQUIRE)
                == SERVER_STATE_CONNECTED) {
            for (int i = 0; i < s->num_volumes; i++) {
                volume = &s->volumes[i];
#if defined(__APPLE__) || FUSE_USE_VERSION < 30
                int running;
                pthread_mutex_lock(&volume->startup_mutex);
                running = volume->priv != NULL;
                pthread_mutex_unlock(&volume->startup_mutex);

                /* Its FUSE unmount would be refused: no reconnect or mark
                 * starts for a logout that cannot follow. */
                if (running) {
                    char safe_mountpoint[PATH_MAX * 4];
                    sanitize_text(volume->mountpoint, safe_mountpoint,
                                  sizeof(safe_mountpoint));
                    log_for_client(NULL, AFPFSD, LOG_NOTICE,
                                   "%s stays mounted: this build cannot unmount it",
                                   safe_mountpoint);
                    continue;
                }

#endif

                if (volume->mounted == AFP_VOLUME_MOUNTED) {
                    char safe_mountpoint[PATH_MAX * 4];
                    sanitize_text(volume->mountpoint,
                                  safe_mountpoint,
                                  sizeof(safe_mountpoint));
                    log_for_client(NULL, AFPFSD, LOG_NOTICE,
                                   "Unmounting %s", safe_mountpoint);
                }

                afp_unmount_volume(volume);
            }
        }

        afp_server_release(s);
    }

    free(held);
}

/*!
 * @brief Stop a volume's FUSE mount, for the library's unmount of it
 *
 * The handle stays valid while startup_mutex is held: afp_destroy(), which
 * libfuse calls before it frees the handle, clears it under the lock.
 *
 * @param[in,out] volume  the volume, which is unmounting
 * @returns 0, or -1 for no volume or mount point, or for a FUSE mount that
 *          this build cannot stop
 */
int fuse_unmount_volume(struct afp_volume * volume)
{
    char safe_mountpoint[PATH_MAX * 4];
    struct fuse *fuse;
    int destroyed;

    if (!volume || !volume->mountpoint[0]) {
        return -1;
    }

    sanitize_text(volume->mountpoint, safe_mountpoint,
                  sizeof(safe_mountpoint));
    pthread_mutex_lock(&volume->startup_mutex);
    fuse = volume->priv;

    if (fuse == NULL) {
        destroyed = volume->destroyed_while_unmounting;
        pthread_mutex_unlock(&volume->startup_mutex);
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "FUSE handle already cleared for %s - skipping unmount",
                       safe_mountpoint);

        /* FUSE's destroy came during this unmount: its thread is ending. */
        if (destroyed && !pthread_equal(pthread_self(), volume->thread)) {
            pthread_join(volume->thread, NULL);
        }

        return 0;
    }

#if !defined(__APPLE__) && FUSE_USE_VERSION >= 30
    pthread_t self = pthread_self();
    pthread_t vol_thread = volume->thread;
    int is_same_thread = pthread_equal(self, vol_thread);
    int wake_rc = 0;
    fuse_exit(fuse);

    /* fuse_exit() only marks the session as exiting.  Wake the FUSE thread
     * with SIGPIPE, matching libfuse's documented wake path, while main()
     * ensures SIGPIPE cannot terminate the daemon if libfuse has not installed
     * its handler yet.  The FUSE thread owns fuse_main() cleanup. */
    if (!is_same_thread && vol_thread) {
        wake_rc = pthread_kill(vol_thread, SIGPIPE);
    }

    pthread_mutex_unlock(&volume->startup_mutex);
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "Stopping FUSE filesystem at %s", safe_mountpoint);

    if (wake_rc != 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Could not wake FUSE thread for %s: %s",
                       safe_mountpoint, strerror(wake_rc));
    }

    if (!is_same_thread && vol_thread) {
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "Waiting for FUSE thread to complete");
        pthread_join(vol_thread, NULL);
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "FUSE thread completed for %s", safe_mountpoint);
    }

    return 0;
#else
    pthread_mutex_unlock(&volume->startup_mutex);
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "Programmatic unmount not supported on this platform");
    return -1;
#endif
}


static int startup_listener(void)
{
    return daemon_socket_create(commandfilename, 5); /* Just one at a time */
}

void close_commands(int command_fd)
{
    daemon_socket_close(command_fd, commandfilename);
}

static void usage(void)
{
    printf("Netatalk Client %s - AFP client FUSE daemon\n"
           "Usage: afpfsd [OPTION]\n"
           "  -l, --logmethod    Either 'syslog' or 'stdout'\n"
           "  -v, --loglevel     LOG_DEBUG|LOG_INFO|LOG_NOTICE|LOG_WARNING|LOG_ERR\n"
           "  -f, --foreground   Do not fork\n"
           "  -d, --debug        Do not fork, debug loglevel, log to stdout\n"
           "  -m, --manager      Run as a manager daemon\n"
           "  -r, --ready-fd     Descriptor to write once listening\n"
           "  -s, --socket-id    Socket filename (for per-mount daemon support)\n",
           NETATALK_CLIENT_VERSION);
}


static int remove_other_daemon(void)
{
    int ret = daemon_socket_cleanup_stale(commandfilename);

    if (ret < 0) {
        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "Daemon is already running and alive\n");
    }

    return ret;
}

/* Manager daemon child tracking */
struct manager_child {
    pid_t pid;
    char socket_id[PATH_MAX];
    char mountpoint[PATH_MAX];
    char volumename[AFP_VOLUME_NAME_UTF8_LEN];
    int ready_fd;   /*!< its ready pipe's read end, -1 once read or closed */
    int told;       /*!< the exit has told it, or given up on it */
    struct manager_child *next;
};

static struct manager_child *child_list = NULL;

/* The longest a spawn waits for its mount point's daemon to listen or end */
#define SPAWN_WAIT_LIMIT_MS 2000

/* What a wait of the manager's ends with */
#define MANAGER_FAILED (-1)
#define MANAGER_TIMEOUT 0
#define MANAGER_READY 1
#define MANAGER_WOKEN 2

/* A byte for each SIGCHLD, SIGINT and SIGTERM, which wakes the manager's
 * wait, and whether one of the last two came */
static int self_pipe[2] = { -1, -1 };
static volatile sig_atomic_t manager_terminated = 0;

#ifdef __linux__
#if FUSE_USE_VERSION >= 30
#define FUSERMOUNT "fusermount3"
#else
#define FUSERMOUNT "fusermount"
#endif
#endif

/*!
 * @brief Take SIGCHLD, SIGINT or SIGTERM in the manager
 *
 * Async-signal-safe.
 *
 * @param[in] signum  the signal
 */
static void manager_signal(int signum)
{
    int saved_errno = errno;
    ssize_t written;

    if (signum != SIGCHLD) {
        manager_terminated = 1;
    }

    /* A full pipe already holds a wake. */
    written = write(self_pipe[1], "", 1);
    (void) written;
    errno = saved_errno;
}

/*!
 * @brief Make the manager's self-pipe and take its signals
 *
 * No SA_RESTART: a signal ends a blocking call, and its byte the next wait.
 * A SIGINT or SIGTERM inherited as ignored (a background job's) stays ignored.
 *
 * @returns 0, or -1 with errno set
 */
static int manager_signals(void)
{
    static const int taken[] = { SIGCHLD, SIGINT, SIGTERM };
    struct sigaction sa;
    sigset_t unblocked;

    if (pipe(self_pipe) != 0) {
        return -1;
    }

    for (int i = 0; i < 2; i++) {
        int flags = fcntl(self_pipe[i], F_GETFL, 0);

        if (flags < 0 || fcntl(self_pipe[i], F_SETFL, flags | O_NONBLOCK) != 0
                || fcntl(self_pipe[i], F_SETFD, FD_CLOEXEC) != 0) {
            return -1;
        }
    }

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = manager_signal;
    sigemptyset(&sa.sa_mask);
    sigemptyset(&unblocked);

    for (size_t i = 0; i < sizeof(taken) / sizeof(taken[0]); i++) {
        struct sigaction old;

        if (sigaction(taken[i], NULL, &old) != 0) {
            return -1;
        }

        /* An inherited SIG_IGN of SIGCHLD would let no daemon be reaped. */
        if ((taken[i] == SIGCHLD || old.sa_handler != SIG_IGN)
                && sigaction(taken[i], &sa, NULL) != 0) {
            return -1;
        }

        sigaddset(&unblocked, taken[i]);
    }

    /* The waits take these even if the manager started with them blocked. */
    return sigprocmask(SIG_UNBLOCK, &unblocked, NULL);
}

/*!
 * @brief Set a deadline some milliseconds from now
 *
 * @param[out] deadline  receives the time, on CLOCK_MONOTONIC
 * @param[in]  ms        the milliseconds, 0 or more
 */
static void deadline_in(struct timespec *deadline, int ms)
{
    clock_gettime(CLOCK_MONOTONIC, deadline);
    deadline->tv_sec += ms / 1000;
    deadline->tv_nsec += (long)(ms % 1000) * 1000000L;

    if (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_sec++;
        deadline->tv_nsec -= 1000000000L;
    }
}

/*!
 * @brief Give the milliseconds left until a deadline
 *
 * @param[in] deadline  the time, on CLOCK_MONOTONIC
 * @returns the milliseconds, 0 once it has passed
 */
static int ms_left(const struct timespec *deadline)
{
    struct timespec now;
    long long left;
    clock_gettime(CLOCK_MONOTONIC, &now);
    left = (long long)(deadline->tv_sec - now.tv_sec) * 1000
           + (deadline->tv_nsec - now.tv_nsec) / 1000000;
    return left > 0 ? (int) left : 0;
}

/*!
 * @brief Wait in one select() on the self-pipe and a descriptor
 *
 * EINTR is retried: the handler's byte then ends the wait.
 *
 * @param[in] fd          the descriptor to wait for, or -1 for none
 * @param[in] timeout_ms  the longest wait, or -1 for none
 * @returns MANAGER_READY when fd can be read, MANAGER_WOKEN when the self-pipe
 *          woke it (now drained), MANAGER_TIMEOUT, or MANAGER_FAILED
 */
static int manager_wait(int fd, int timeout_ms)
{
    struct timespec deadline = { 0, 0 };
    int top = fd > self_pipe[0] ? fd : self_pipe[0];

    if (timeout_ms >= 0) {
        deadline_in(&deadline, timeout_ms);
    }

    for (;;) {
        struct timeval left = { 0, 0 };
        struct timeval *limit = NULL;
        fd_set rds;
        int ret;
        FD_ZERO(&rds);
        FD_SET(self_pipe[0], &rds);

        if (fd >= 0) {
            FD_SET(fd, &rds);
        }

        if (timeout_ms >= 0) {
            int ms = ms_left(&deadline);
            left.tv_sec = ms / 1000;
            left.tv_usec = (ms % 1000) * 1000;
            limit = &left;
        }

        ret = select(top + 1, &rds, NULL, NULL, limit);

        if (ret < 0 && errno == EINTR) {
            continue;
        }

        if (ret < 0) {
            return MANAGER_FAILED;
        }

        if (ret == 0) {
            return MANAGER_TIMEOUT;
        }

        if (FD_ISSET(self_pipe[0], &rds)) {
            char bytes[16];

            /* The pipe is non-blocking: the reads end once it is empty. */
            while (read(self_pipe[0], bytes, sizeof(bytes)) > 0) {
                continue;
            }

            return MANAGER_WOKEN;
        }

        return MANAGER_READY;
    }
}

/*!
 * @brief Connect to a daemon's socket without waiting
 *
 * An AF_UNIX connect never pends: a full listen queue refuses it, with
 * EAGAIN on Linux and ECONNREFUSED on FreeBSD and macOS. A socket whose
 * listener runs as another user is no daemon of the manager's.
 *
 * @param[in] path  the socket's path
 * @returns the connected socket, made blocking again, or -1 with errno set,
 *          EPERM for another user's listener
 */
static int connect_nonblocking(const char *path)
{
    struct sockaddr_un sa;
    uid_t peer;
    int error;
    int flags;
    int sock;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;

    if (strlcpy(sa.sun_path, path, sizeof(sa.sun_path))
            >= sizeof(sa.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    if ((sock = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) {
        return -1;
    }

    flags = fcntl(sock, F_GETFL, 0);

    if (flags < 0 || fcntl(sock, F_SETFL, flags | O_NONBLOCK) != 0
            || connect(sock, (struct sockaddr *)&sa, sizeof(sa)) != 0
            || fcntl(sock, F_SETFL, flags) != 0) {
        error = errno;
        close(sock);
        errno = error;
        return -1;
    }

    if (afpfsd_ipc_peer_uid(sock, &peer) != 0 || peer != geteuid()) {
        char safe_path[PATH_MAX * 4];
        close(sock);
        sanitize_text(path, safe_path, sizeof(safe_path));
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Socket %s: another user listens on it; refused",
                       safe_path);
        errno = EPERM;
        return -1;
    }

    return sock;
}

static int append_text(char *text, size_t size, int *pos, const char *src)
{
    size_t available;
    size_t len;

    if (*pos < 0 || (size_t) * pos >= size) {
        if (size > 0) {
            text[size - 1] = '\0';
            *pos = (int)size - 1;
        }

        return -1;
    }

    available = size - (size_t) * pos;
    len = strnlen(src, available);
    memcpy(text + *pos, src, len);

    if (len >= available) {
        *pos = (int)size - 1;
        text[*pos] = '\0';
        return -1;
    }

    *pos += (int)len;
    text[*pos] = '\0';
    return 0;
}

static int send_response(int client_fd, char result, const void *data,
                         size_t data_len)
{
    if (data_len > UINT_MAX) {
        return -1;
    }

    struct afpfsd_ipc_response response = {
        .result = result,
        .len = (unsigned int)data_len,
    };

    if (afpfsd_ipc_write_all(client_fd, &response, sizeof(response)) < 0) {
        return -1;
    }

    if (data_len != 0
            && afpfsd_ipc_write_all(client_fd, data, data_len) < 0) {
        return -1;
    }

    return 0;
}

/*!
 * @brief Tell the daemon at a socket to exit, by a connect that never waits
 *
 * It reads no answer: a daemon that reads EXIT ends.
 *
 * @param[in] socket_path  the daemon's socket
 * @returns 0 once told, or -1 with errno set when the socket refuses, is
 *          gone, or takes no command
 */
static int send_exit_to_socket(const char *socket_path)
{
    unsigned char cmd = AFPFSD_IPC_COMMAND_EXIT;
    int sock = connect_nonblocking(socket_path);
    int error;
    int rc;

    if (sock < 0) {
        return -1;
    }

    rc = afpfsd_ipc_write_all(sock, &cmd, sizeof(cmd));
    error = errno;

    if (rc < 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Could not send exit command to child daemon");
    }

    shutdown(sock, SHUT_RDWR);
    close(sock);
    errno = error;
    return rc;
}

/* Find child by mountpoint */
static struct manager_child *find_child_by_mountpoint(const char *mountpoint,
                                                      int client_fd)
{
    for (struct manager_child *child = child_list; child; child = child->next) {
        if (strcmp(child->mountpoint, mountpoint) == 0) {
            return child;
        }
    }

    /* Not found - send error if client_fd provided */
    if (client_fd >= 0) {
        char text[1024];
        int len = sizeof(text);
        int pos = 0;
        text[0] = '\0';

        if (afp_status_header(text, &len) >= 0) {
            pos = strlen(text);
        }

        char safe_mountpoint[PATH_MAX * 4];
        sanitize_text(mountpoint, safe_mountpoint,
                      sizeof(safe_mountpoint));
        append_text(text, sizeof(text), &pos, "No mount found at ");
        append_text(text, sizeof(text), &pos, safe_mountpoint);
        append_text(text, sizeof(text), &pos, "\n");

        if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR, text,
                          strlen(text)) < 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "Failed to send mount-not-found response to client");
        }
    }

    return NULL;
}

/*!
 * @brief Connect to a mount's daemon, by a connect that never waits
 *
 * A refusal answers the client as a daemon that cannot be reached.
 *
 * @param[in] socket_path  the daemon's socket
 * @param[in] mountpoint   its mount point, for the client's answer
 * @param[in] client_fd    connected socket of the client, or -1 for none
 * @returns the connected socket, blocking, or -1 once the client, if any,
 *          has been answered
 */
static int connect_to_child_socket(const char *socket_path,
                                   const char *mountpoint,
                                   int client_fd)
{
    int child_sock = connect_nonblocking(socket_path);

    if (child_sock < 0 && errno == ENAMETOOLONG) {
        if (client_fd >= 0) {
            char text[1024];
            char safe_mountpoint[PATH_MAX * 4];
            int pos = 0;
            text[0] = '\0';
            sanitize_text(mountpoint, safe_mountpoint,
                          sizeof(safe_mountpoint));
            append_text(text, sizeof(text), &pos,
                        "Socket path too long for ");
            append_text(text, sizeof(text), &pos, safe_mountpoint);
            append_text(text, sizeof(text), &pos, "\n");

            if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR, text,
                              strlen(text)) < 0) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Failed to send socket-path error response to client");
            }
        }

        return -1;
    }

    if (child_sock < 0) {
        if (client_fd >= 0) {
            char text[1024];
            int len = sizeof(text);
            int pos = 0;

            if (afp_status_header(text, &len) >= 0) {
                pos = strlen(text);
            }

            snprintf(text + pos, sizeof(text) - pos,
                     "Could not connect to daemon\n");

            if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR, text,
                              strlen(text)) < 0) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Failed to send connection error response to client");
            }
        }

        return -1;
    }

    return child_sock;
}

/*!
 * @brief Send a command and its request to a mount's daemon in one write
 *
 * @param[in] child_sock  connected socket of the mount's daemon
 * @param[in] command     the command byte
 * @param[in] request     the command's request
 * @param[in] length      bytes of request, up to a status request's length
 * @returns 0, or -1 when the request is too long or the write fails
 */
static int send_child_command(int child_sock, unsigned char command,
                              const void *request, size_t length)
{
    char message[1 + sizeof(struct afpfsd_ipc_status_request)];

    if (length >= sizeof(message)) {
        return -1;
    }

    message[0] = (char) command;
    memcpy(message + 1, request, length);
    return afpfsd_ipc_write_all(child_sock, message, length + 1);
}

/*!
 * @brief Wait for a mount's daemon's answer and pass it to the client
 *
 * The wait has no timer: the daemon's end, or a termination, ends it with an
 * error to the client.
 *
 * @param[in] child_sock  connected socket of the mount's daemon
 * @param[in] client_fd   connected socket of the client
 * @returns 0, or -1 when the exchange with either fails
 */
static int forward_child_response(int child_sock, int client_fd)
{
    struct afpfsd_ipc_response response;
    char *buffer = NULL;
    int woke;

    while ((woke = manager_wait(child_sock, -1)) == MANAGER_WOKEN
            && !manager_terminated) {
        reap_children();
    }

    if (woke != MANAGER_READY
            || afpfsd_ipc_read_all(child_sock, &response,
                                   sizeof(response)) < 0) {
        goto child_error;
    }

    if (response.len > AFPFSD_IPC_MAX_RESPONSE) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Child response exceeds maximum allowed size");
        goto child_error;
    }

    if (response.len > 0) {
        buffer = malloc(response.len);

        if (!buffer || afpfsd_ipc_read_all(child_sock, buffer,
                                           response.len) < 0) {
            free(buffer);
            goto child_error;
        }
    }

    if (send_response(client_fd, response.result, buffer, response.len) < 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Failed to forward response to client");
        free(buffer);
        return -1;
    }

    free(buffer);
    return 0;
child_error:

    if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR, NULL, 0) < 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Failed to send error response to client");
    }

    return -1;
}

/*!
 * @brief Record a daemon the manager started, with its ready pipe
 *
 * Without memory for a record, the daemon runs on unrecorded.
 *
 * @param[in] pid         the daemon's process
 * @param[in] socket_id   the socket it listens on
 * @param[in] mountpoint  the mount point it serves
 * @param[in] volumename  the volume it mounts, or NULL
 * @param[in] ready_fd    its ready pipe's read end, which the call takes over
 */
static void add_child(pid_t pid, const char *socket_id, const char *mountpoint,
                      const char *volumename, int ready_fd)
{
    struct manager_child *child = malloc(sizeof(struct manager_child));

    if (!child) {
        close(ready_fd);
        return;
    }

    child->pid = pid;
    strlcpy(child->socket_id, socket_id, sizeof(child->socket_id));
    strlcpy(child->mountpoint, mountpoint, sizeof(child->mountpoint));
    strlcpy(child->volumename, volumename ? volumename : "",
            sizeof(child->volumename));
    child->ready_fd = ready_fd;
    child->told = 0;
    child->next = child_list;
    child_list = child;
}

/*!
 * @brief Forget a daemon, closing its ready pipe
 *
 * @param[in] pid  the daemon's process
 */
static void remove_child(pid_t pid)
{
    struct manager_child **curr = &child_list;

    while (*curr) {
        if ((*curr)->pid == pid) {
            struct manager_child *to_free = *curr;
            *curr = (*curr)->next;

            if (to_free->ready_fd >= 0) {
                close(to_free->ready_fd);
            }

            free(to_free);
            return;
        }

        curr = &(*curr)->next;
    }
}

/*!
 * @brief Detach the FUSE mount at a path
 *
 * On Linux a user unmounts through the setuid fusermount helper, lazily so
 * a busy mount detaches at once; elsewhere a mount's owner may force it.
 *
 * @param[in] path  the mount point
 * @returns 0, or -1 when the mount stays
 */
static int release_mount(const char *path)
{
#ifdef __linux__
    int status;
    pid_t pid = fork();

    if (pid < 0) {
        return -1;
    }

    if (pid == 0) {
        execlp(FUSERMOUNT, FUSERMOUNT, "-u", "-z", path, (char *) NULL);
        _exit(127);
    }

    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }

    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
#else
    return unmount(path, MNT_FORCE);
#endif
}

/* The longest wait for a mount point's attributes */
#define PROBE_WAIT_MS 2000

/*!
 * @brief Test whether the mount at a path has lost its FUSE daemon
 *
 * The kernel answers ENOTCONN for a dead FUSE mount once it asks the daemon;
 * Linux answers stat() from attributes cached for attr_timeout.
 *
 * @param[in] path  the mount point
 * @returns 1 for a dead mount, 0 otherwise
 */
static int mount_is_dead(const char *path)
{
    struct timespec deadline;
    unsigned char dead = 0;
    int verdict[2];
    pid_t pid;

    if (pipe(verdict) != 0) {
        return 0;
    }

    pid = fork();

    if (pid < 0) {
        close(verdict[0]);
        close(verdict[1]);
        return 0;
    }

    if (pid == 0) {
        close(verdict[0]);
        /* musl before 1.2.5 has the flag without statx(). */
#if defined(AT_STATX_FORCE_SYNC) && defined(STATX_TYPE)
        struct statx stx;
        dead = statx(AT_FDCWD, path, AT_STATX_FORCE_SYNC, STATX_TYPE,
                     &stx) != 0 && errno == ENOTCONN;
#else
        struct stat st;
        dead = stat(path, &st) != 0 && errno == ENOTCONN;
#endif
        _exit(write(verdict[1], &dead, 1) == 1 ? 0 : 1);
    }

    close(verdict[1]);
    deadline_in(&deadline, PROBE_WAIT_MS);

    for (;;) {
        int ms = ms_left(&deadline);
        struct timeval left = { ms / 1000, (ms % 1000) * 1000 };
        fd_set rds;
        int ret;
        FD_ZERO(&rds);
        FD_SET(verdict[0], &rds);
        ret = select(verdict[0] + 1, &rds, NULL, NULL, &left);

        if (ret < 0 && errno == EINTR) {
            continue;
        }

        if (ret <= 0) {
            break;
        }

        /* A verdict, or the pipe's end: the child has done. */
        if (read(verdict[0], &dead, 1) != 1) {
            dead = 0;
        }

        close(verdict[0]);

        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
            continue;
        }

        return dead;
    }

    close(verdict[0]);
    /* A hung mount holds the child: it is killed, not waited for */
    kill(pid, SIGKILL);
    return 0;
}

/*!
 * @brief Release the mount at a path when its daemon has ended
 *
 * @param[in] path  the mount point
 * @returns 1 when a mount was released, 0 when none is dead there or the
 *          path does not answer, -1 when a dead mount stays
 */
int release_dead_mount(const char *path)
{
    char safe_path[PATH_MAX * 4];

    if (!mount_is_dead(path)) {
        return 0;
    }

    sanitize_text(path, safe_path, sizeof(safe_path));

    if (release_mount(path) < 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Could not release the mount at %s", safe_path);
        return -1;
    }

    log_for_client(NULL, AFPFSD, LOG_NOTICE,
                   "Released the mount at %s, whose daemon had ended",
                   safe_path);
    return 1;
}

/*!
 * @brief Find a recorded daemon by its process
 *
 * @param[in] pid  the daemon's process
 * @returns its record, or NULL once it has been reaped
 */
static struct manager_child *find_child_by_pid(pid_t pid)
{
    struct manager_child *child = child_list;

    while (child && child->pid != pid) {
        child = child->next;
    }

    return child;
}

/*!
 * @brief Reap ended children; forget each daemon and release any mount it left
 *
 * Any child is reaped, so neither an unrecorded one nor an orphan that a
 * manager running as a container's init adopts stays a zombie.
 */
static void reap_children(void)
{
    pid_t pid;
    int status;

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        const struct manager_child *child = find_child_by_pid(pid);
        char safe_mountpoint[PATH_MAX * 4];

        if (child == NULL) {
            continue;
        }

        sanitize_text(child->mountpoint, safe_mountpoint,
                      sizeof(safe_mountpoint));

        if (WIFSIGNALED(status)) {
            log_for_client(NULL, AFPFSD, LOG_NOTICE,
                           "The daemon of %s ended with signal %d",
                           safe_mountpoint, WTERMSIG(status));
        } else {
            log_for_client(NULL, AFPFSD, LOG_INFO,
                           "The daemon of %s exited with status %d",
                           safe_mountpoint, WEXITSTATUS(status));
        }

        release_dead_mount(child->mountpoint);
        remove_child(pid);
    }
}

/*!
 * @brief Whether a socket is a recorded daemon's
 *
 * @param[in] path  the socket's path
 * @returns 1 for a recorded daemon's socket, 0 otherwise
 */
static int records_socket(const char *path)
{
    for (const struct manager_child *child = child_list; child;
            child = child->next) {
        if (strcmp(child->socket_id, path) == 0) {
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief Wait for a recorded daemon's ready byte, or its end
 *
 * The byte comes once the daemon listens; its end comes as SIGCHLD.
 *
 * @param[in,out] child     the daemon's record, freed once it has ended
 * @param[in]     limit_ms  the longest wait, in milliseconds
 * @returns 1 on its byte, 0 once it has ended and been reaped, or -1 at the
 *          limit or at a termination
 */
static int await_ready(struct manager_child *child, int limit_ms)
{
    struct timespec deadline;
    pid_t pid = child->pid;
    deadline_in(&deadline, limit_ms);

    for (;;) {
        int woke = manager_wait(child->ready_fd, ms_left(&deadline));

        if (woke == MANAGER_READY) {
            char byte;
            ssize_t got;

            do {
                got = read(child->ready_fd, &byte, 1);
            } while (got < 0 && errno == EINTR);

            close(child->ready_fd);
            child->ready_fd = -1;

            if (got == 1) {
                return 1;
            }

            /* Its end closed the pipe; SIGCHLD follows. */
            continue;
        }

        if (woke != MANAGER_WOKEN || manager_terminated) {
            return -1;
        }

        reap_children();

        if ((child = find_child_by_pid(pid)) == NULL) {
            return 0;
        }
    }
}

/*!
 * @brief Tell each recorded daemon to exit, once
 *
 * A daemon refuses while it starts, ends or is wedged; one still refusing
 * at the deadline is killed.
 *
 * @param[in] deadline  the end of the exit's spawn wait, on CLOCK_MONOTONIC
 */
static void tell_recorded(const struct timespec *deadline)
{
    for (;;) {
        struct manager_child *child = child_list;
        char safe_mountpoint[PATH_MAX * 4];
        int ready;

        while (child && child->told) {
            child = child->next;
        }

        if (child == NULL) {
            return;
        }

        if (send_exit_to_socket(child->socket_id) == 0) {
            child->told = 1;
            continue;
        }

        /* A reap in the wait can free any record: the walk starts over. */
        ready = await_ready(child, ms_left(deadline));

        if (manager_terminated) {
            return;
        }

        /* A byte written long before reads the same: the send decides. */
        if (ready >= 0) {
            continue;
        }

        if (send_exit_to_socket(child->socket_id) != 0) {
            sanitize_text(child->mountpoint, safe_mountpoint,
                          sizeof(safe_mountpoint));
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "The daemon of %s gave no answer", safe_mountpoint);
            kill(child->pid, SIGKILL);
        }

        child->told = 1;
    }
}

/*!
 * @brief Tell every mount daemon to exit, and wait for the recorded ones to end
 *
 * The wait for the ends has no timer: a slow end on a live server cannot be
 * told from a hang.
 */
static void exit_all_daemons(void)
{
    struct timespec deadline;
    const char **again = NULL;
    size_t queued = 0;
    glob_t g = {0};
    char pattern[PATH_MAX];
    int len = snprintf(pattern, sizeof(pattern), "%s-%d-*",
                       AFPFSD_IPC_SOCKET_PATH, (int) geteuid());
    deadline_in(&deadline, SPAWN_WAIT_LIMIT_MS);

    if (len > 0 && (size_t)len < sizeof(pattern)
            && glob(pattern, 0, NULL, &g) == 0) {
        again = calloc(g.gl_pathc, sizeof(*again));

        for (size_t i = 0; i < g.gl_pathc; i++) {
            const char *path = g.gl_pathv[i];

            /* The manager's own socket, and a recorded daemon's, which is
             * told from its record */
            if (strcmp(path, commandfilename) == 0 || records_socket(path)) {
                continue;
            }

            /* Linux's EAGAIN is a live daemon's full queue; any other
             * refusal is mostly a stale name that a dead daemon left. */
            if (send_exit_to_socket(path) != 0 && errno == EAGAIN && again) {
                again[queued++] = path;
            }
        }
    }

    tell_recorded(&deadline);

    /* A full queue's second connect comes at the deadline. */
    while (queued > 0 && !manager_terminated
            && manager_wait(-1, ms_left(&deadline)) == MANAGER_WOKEN) {
        reap_children();
    }

    for (size_t i = 0; i < queued && !manager_terminated; i++) {
        if (send_exit_to_socket(again[i]) != 0) {
            char safe_path[PATH_MAX * 4];
            sanitize_text(again[i], safe_path, sizeof(safe_path));
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "The daemon at %s gave no answer", safe_path);
        }
    }

    while (child_list != NULL && !manager_terminated) {
        reap_children();

        if (child_list != NULL && manager_wait(-1, -1) == MANAGER_FAILED) {
            break;
        }
    }

    /* A termination during the exit ends its daemons too, unwaited for. */
    if (manager_terminated) {
        for (const struct manager_child *child = child_list; child;
                child = child->next) {
            kill(child->pid, SIGKILL);
        }
    }

    free(again);
    globfree(&g);
}

/*!
 * @brief Start the daemon of a mount point and keep its record
 *
 * In the foreground the daemon keeps the pid that the manager waits for. It
 * writes a byte to its --ready-fd once it listens.
 *
 * @param[in] socket_id   the socket the daemon listens on
 * @param[in] mountpoint  the mount point it serves
 * @param[in] volumename  the volume it mounts, or NULL
 * @returns 0, or -1 when the pipe or the fork fails
 */
static int start_mount_daemon(char *socket_id, const char *mountpoint,
                              const char *volumename)
{
    char ready_arg[12];
    int ready[2];
    pid_t pid;

    if (pipe(ready) != 0) {
        return -1;
    }

    /* Only the write end crosses the daemon's exec. */
    pid = fcntl(ready[0], F_SETFD, FD_CLOEXEC) == 0 ? fork() : -1;

    if (pid < 0) {
        close(ready[0]);
        close(ready[1]);
        return -1;
    }

    if (pid == 0) {
        /* Child process - exec mount daemon */
        char *log_method_str = (current_log_method & LOG_METHOD_STDOUT)
                               ? "stdout" : "syslog";
        /* Type cast away const for execvp() */
        char *log_level_str = (char *) log_level_to_string(current_log_level);
        char *argv[11];
        int argc = 0;
        snprintf(ready_arg, sizeof(ready_arg), "%d", ready[1]);
        argv[argc++] = "afpfsd";
        argv[argc++] = "--socket-id";
        argv[argc++] = socket_id;
        argv[argc++] = "--logmethod";
        argv[argc++] = log_method_str;
        argv[argc++] = "--loglevel";
        argv[argc++] = log_level_str;
        argv[argc++] = "--foreground";
        argv[argc++] = "--ready-fd";
        argv[argc++] = ready_arg;
        argv[argc] = NULL;
        execvp("afpfsd", argv);
        /* If exec fails */
        _exit(1);
    }

    /* Parent process */
    close(ready[1]);
    add_child(pid, socket_id, mountpoint, volumename, ready[0]);
    return 0;
}

/*!
 * @brief Answer an unmount of a mount point no daemon serves
 *
 * Only a dead mount is released; anything else there is not this client's.
 *
 * @param[in] client_fd   connected socket of the client
 * @param[in] mountpoint  the mount point
 * @returns 0, or -1 when the answer cannot be sent
 */
static int unmount_without_daemon(int client_fd, const char *mountpoint)
{
    char text[1024];
    char safe_mountpoint[PATH_MAX * 4];
    char result = AFPFSD_IPC_RESULT_OK;
    int pos = 0;
    int released;
    text[0] = '\0';
    sanitize_text(mountpoint, safe_mountpoint, sizeof(safe_mountpoint));
    released = release_dead_mount(mountpoint);

    if (released > 0) {
        append_text(text, sizeof(text), &pos, "Volume ");
        append_text(text, sizeof(text), &pos, safe_mountpoint);
        append_text(text, sizeof(text), &pos, " unmounted\n");
    } else {
        result = AFPFSD_IPC_RESULT_ERROR;
        append_text(text, sizeof(text), &pos,
                    released < 0
                    ? "Could not release the dead mount on "
                    : "Netatalk Client doesn't have anything mounted on ");
        append_text(text, sizeof(text), &pos, safe_mountpoint);
        append_text(text, sizeof(text), &pos, "\n");
    }

    return send_response(client_fd, result, text, strlen(text));
}

/*!
 * @brief Wait until a daemon of a mount point listens, or none is left
 *
 * A recorded daemon that does not listen is starting, or ending: one stops
 * listening after its last unmount or a mount that left it no server.
 *
 * @param[in] mountpoint  the mount point
 * @returns 0 once no daemon of the mount point is left, 1 when one listens,
 *          -1 when one neither listens nor ends in time, or at a termination
 */
static int wait_for_mount_daemon(const char *mountpoint)
{
    struct manager_child *child;

    while ((child = find_child_by_mountpoint(mountpoint, -1)) != NULL) {
        int sock = connect_to_child_socket(child->socket_id, mountpoint, -1);
        int ready;

        if (sock >= 0) {
            close(sock);
            return 1;
        }

        ready = await_ready(child, SPAWN_WAIT_LIMIT_MS);

        /* A byte written long before reads the same: the connect decides. */
        if (ready > 0) {
            continue;
        }

        if (ready < 0) {
            if (manager_terminated) {
                return -1;
            }

            sock = connect_to_child_socket(child->socket_id, mountpoint, -1);

            if (sock < 0) {
                return -1;
            }

            close(sock);
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief Execute one command a client sends the FUSE manager
 *
 * Starts a daemon unless one serves the mount point, lists the mounts it
 * spawned, forwards a mount's commands, and releases a dead daemon's mount.
 *
 * @param[in] client_fd  connected socket of the client
 * @returns 0, -1 when the exchange or the command fails, or -2 when the
 *          client asks the manager to exit
 */
static int handle_manager_command(int client_fd)
{
    unsigned char command;

    if (afpfsd_ipc_read_all(client_fd, &command, sizeof(command)) < 0) {
        return -1;
    }

    switch (command) {
    case AFPFSD_IPC_COMMAND_SPAWN_MOUNT: {
        struct afpfsd_ipc_spawn_mount_request req;
        unsigned char result = AFPFSD_IPC_RESULT_ERROR;
        int command_result = 0;
        int request_is_valid;

        if (afpfsd_ipc_read_all(client_fd, &req, sizeof(req)) < 0) {
            return -1;
        }

        request_is_valid = AFPFSD_IPC_FIELD_ENDS(req.mountpoint)
                           && AFPFSD_IPC_FIELD_ENDS(req.socket_id)
                           && AFPFSD_IPC_FIELD_ENDS(req.volumename);
        int serving = request_is_valid ? wait_for_mount_daemon(req.mountpoint)
                      : 0;

        /* A termination ends the manager; the client sees its socket end. */
        if (manager_terminated) {
            return -1;
        }

        if (serving > 0) {
            /* The mount point's daemon answers the client's mount itself. */
            result = AFPFSD_IPC_RESULT_OK;
        } else if (serving < 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "A mount point's daemon neither listens nor ends");
        } else if (request_is_valid) {
            struct manager_child *child;
            int ready = 1;
            release_dead_mount(req.mountpoint);
            command_result = start_mount_daemon(req.socket_id, req.mountpoint,
                                                req.volumename);
            child = find_child_by_mountpoint(req.mountpoint, -1);

            /* Answered once it listens; a daemon left unrecorded runs on
             * unwatched, for afpc to reach. */
            if (child != NULL) {
                ready = await_ready(child, SPAWN_WAIT_LIMIT_MS);
            }

            /* One that ended may have met a foreground daemon of the mount
             * point on its socket, which then serves the mount. */
            if (ready == 0) {
                int sock = connect_nonblocking(req.socket_id);

                if (sock >= 0) {
                    close(sock);
                    ready = 1;
                }
            }

            if (command_result == 0 && ready > 0) {
                result = AFPFSD_IPC_RESULT_OK;
            }
        }

        if (afpfsd_ipc_write_all(client_fd, &result, sizeof(result)) < 0) {
            return -1;
        }

        if (command_result < 0) {
            return -1;
        }

        break;
    }

    case AFPFSD_IPC_COMMAND_EXIT: {
        if (send_response(client_fd, AFPFSD_IPC_RESULT_OK, NULL, 0) < 0) {
            return -1;
        }

        return -2;  /* Signal to exit manager; caller closes client_fd */
    }

    case AFPFSD_IPC_COMMAND_PING: {
        unsigned char result = AFPFSD_IPC_RESULT_OK;

        if (afpfsd_ipc_write_all(client_fd, &result, sizeof(result)) < 0) {
            return -1;
        }

        break;
    }

    case AFPFSD_IPC_COMMAND_STATUS: {
        struct afpfsd_ipc_status_request req;

        if (afpfsd_ipc_read_all(client_fd, &req, sizeof(req)) < 0) {
            /* Read error */
            if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR,
                              NULL, 0) < 0) {
                return -1;
            }

            break;
        }

        if (!AFPFSD_IPC_FIELD_ENDS(req.volumename)
                || !AFPFSD_IPC_FIELD_ENDS(req.servername)
                || !AFPFSD_IPC_FIELD_ENDS(req.mountpoint)) {
            if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR,
                              NULL, 0) < 0) {
                return -1;
            }

            break;
        }

        /* Check if mountpoint was specified */
        if (req.mountpoint[0] != '\0') {
            /* Forward to specific child daemon */
            const struct manager_child *child = find_child_by_mountpoint(req.mountpoint,
                client_fd);

            if (!child) {
                break;
            }

            int child_sock = connect_to_child_socket(child->socket_id, req.mountpoint,
                                                     client_fd);

            if (child_sock < 0) {
                break;
            }

            /* Send command to child */
            if (send_child_command(child_sock, AFPFSD_IPC_COMMAND_STATUS,
                                   &req, sizeof(req)) < 0) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Failed to send status command to child daemon");

                if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR,
                                  NULL, 0) < 0) {
                    close(child_sock);
                    return -1;
                }

                close(child_sock);
                break;
            }

            forward_child_response(child_sock, client_fd);
            close(child_sock);
        } else {
            /* Manager daemon: return overview with header and list of mounts */
            char text[4096];
            int len = sizeof(text);
            int pos = 0;
            int count = 0;
            struct manager_child *child;

            /* Include the standard header */
            if (afp_status_header(text, &len) >= 0) {
                pos = strlen(text);
                len = sizeof(text) - pos;
            }

            /* Active mounts: ended daemons are reaped before each command. */
            for (child = child_list; child; child = child->next) {
                count++;
            }

            if (count == 0) {
                append_text(text, sizeof(text), &pos,
                            "Manager daemon: no active mounts");
            } else {
                char count_text[64];
                snprintf(count_text, sizeof(count_text),
                         "Manager daemon: %d active mount%s",
                         count, count == 1 ? "" : "s");
                append_text(text, sizeof(text), &pos, count_text);
                append_text(text, sizeof(text), &pos, "\n");

                /* List mountpoints with volume names */
                for (child = child_list; child; child = child->next) {
                    char safe_volumename[AFP_VOLUME_NAME_UTF8_LEN * 4];
                    char safe_mountpoint[PATH_MAX * 4];
                    sanitize_text(child->volumename, safe_volumename,
                                  sizeof(safe_volumename));
                    sanitize_text(child->mountpoint, safe_mountpoint,
                                  sizeof(safe_mountpoint));

                    if (child->volumename[0] != '\0') {
                        append_text(text, sizeof(text), &pos, "  ");
                        append_text(text, sizeof(text), &pos, safe_volumename);
                        append_text(text, sizeof(text), &pos, ": ");
                        append_text(text, sizeof(text), &pos, safe_mountpoint);
                        append_text(text, sizeof(text), &pos, "\n");
                    } else {
                        append_text(text, sizeof(text), &pos, "  ");
                        append_text(text, sizeof(text), &pos, safe_mountpoint);
                        append_text(text, sizeof(text), &pos, "\n");
                    }

                    if (pos >= (int)sizeof(text) - 1) {
                        break;
                    }
                }

                append_text(text, sizeof(text), &pos,
                            "\nRun 'afpc fs status [mountpoint]' for details");
            }

            append_text(text, sizeof(text), &pos, "\n");

            if (send_response(client_fd, AFPFSD_IPC_RESULT_OK, text,
                              strlen(text)) < 0) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Failed to send status response to client");
                return -1;
            }
        }

        break;
    }

    case AFPFSD_IPC_COMMAND_SUSPEND:
    case AFPFSD_IPC_COMMAND_RESUME:
    case AFPFSD_IPC_COMMAND_UNMOUNT: {
        /* Forwarded; afpc sends an unmount here when no daemon listens. */
        _Static_assert(sizeof(struct afpfsd_ipc_unmount_request)
                       == sizeof(struct afpfsd_ipc_suspend_request)
                       && sizeof(struct afpfsd_ipc_resume_request)
                       == sizeof(struct afpfsd_ipc_suspend_request),
                       "each request is the mount point alone");
        struct afpfsd_ipc_suspend_request req;

        if (afpfsd_ipc_read_all(client_fd, &req, sizeof(req)) < 0) {
            if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR,
                              NULL, 0) < 0) {
                return -1;
            }

            break;
        }

        if (!AFPFSD_IPC_FIELD_ENDS(req.mountpoint)) {
            if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR,
                              NULL, 0) < 0) {
                return -1;
            }

            break;
        }

        if (command == AFPFSD_IPC_COMMAND_UNMOUNT
                && find_child_by_mountpoint(req.mountpoint, -1) == NULL) {
            if (unmount_without_daemon(client_fd, req.mountpoint) < 0) {
                return -1;
            }

            break;
        }

        const struct manager_child *child = find_child_by_mountpoint(req.mountpoint,
            client_fd);

        if (!child) {
            break;
        }

        int child_sock = connect_to_child_socket(child->socket_id, req.mountpoint,
                                                 client_fd);

        if (child_sock < 0) {
            break;
        }

        /* Send command to child */
        if (send_child_command(child_sock, command, &req, sizeof(req)) < 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "Failed to forward a command to child daemon");

            if (send_response(client_fd, AFPFSD_IPC_RESULT_ERROR,
                              NULL, 0) < 0) {
                close(child_sock);
                return -1;
            }

            close(child_sock);
            break;
        }

        forward_child_response(child_sock, client_fd);
        close(child_sock);
        break;
    }

    default:
        /* Unknown command */
        break;
    }

    return 0;
}

/*!
 * @brief Run the manager, one client command at a time
 *
 * A termination alone ends the manager and leaves its daemons running. An
 * exit it has answered tells them to exit; a termination then kills its own.
 *
 * @returns 0 once asked to exit, at a termination or when its wait fails,
 *          or -1 when the signals or the listener cannot be taken
 */
static int run_manager_daemon(void)
{
    char safe_commandfilename[PATH_MAX * 4];
    int exiting = 0;
    int listen_fd;

    if (manager_signals() != 0) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "Could not take the manager's signals: %s",
                       strerror(errno));
        return -1;
    }

    listen_fd = startup_listener();

    if (listen_fd < 0) {
        return -1;
    }

    sanitize_text(commandfilename, safe_commandfilename,
                  sizeof(safe_commandfilename));
    log_for_client(NULL, AFPFSD, LOG_NOTICE,
                   "Starting manager daemon on %s", safe_commandfilename);

    while (!manager_terminated) {
        reap_children();
        int woke = manager_wait(listen_fd, -1);

        if (woke == MANAGER_FAILED) {
            break;
        }

        if (woke == MANAGER_READY) {
            struct sockaddr_un client_addr;
            socklen_t client_len = sizeof(client_addr);
            int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);

            if (client_fd < 0) {
                continue;
            }

            struct timeval command_wait = { COMMAND_WAIT_S, 0 };

            /* A spawned daemon inherits no client socket. */
            if (fcntl(client_fd, F_SETFD, FD_CLOEXEC) != 0
                    || setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO,
                                  &command_wait, sizeof(command_wait)) != 0) {
                close(client_fd);
                continue;
            }

            /* The command sees no daemon that ended since the pass began. */
            reap_children();
            int result = handle_manager_command(client_fd);
            close(client_fd);

            if (result == -2) {
                /* Exit requested */
                exiting = 1;
                break;
            }
        }
    }

    close_commands(listen_fd);

    /* An exit that was answered ends the daemons, a termination or not. */
    if (exiting) {
        exit_all_daemons();
    }

    return 0;
}

/*!
 * @brief Fork into the background, in a session of its own
 *
 * A terminal's signals then miss the daemon, and unless it logs to stdout, a
 * pipe that $(mount_afpfs ...) reads to its end does not stay open.
 *
 * @returns 1 in the child, 0 in the parent or when the fork fails
 */
static int go_background(void)
{
    int null;

    if (fork() != 0) {
        return 0;
    }

    setsid();

    if ((null = open("/dev/null", O_RDWR)) >= 0) {
        dup2(null, STDIN_FILENO);

        if (current_log_method & LOG_METHOD_STDOUT) {
            dup2(STDOUT_FILENO, STDERR_FILENO);
        } else {
            dup2(null, STDOUT_FILENO);
            dup2(null, STDERR_FILENO);
        }

        if (null > STDERR_FILENO) {
            close(null);
        }
    }

    return 1;
}

/*!
 * @brief Start afpfsd as the manager or as the daemon of a mount
 *
 * @param[in] argc  argument count
 * @param[in] argv  the options
 * @returns 0, or -1 for a bad option, a failed start or another daemon on
 *          the socket; a background start returns 0 even if fork() fails
 */
int main(int argc, char *argv[])
{
    int option_index = 0;
    struct option long_options[] = {
        {"logmethod", 1, 0, 'l'},
        {"loglevel", 1, 0, 'v'},
        {"foreground", 0, 0, 'f'},
        {"debug", 0, 0, 'd'},
        {"socket-id", 1, 0, 's'},
        {"manager", 0, 0, 'm'},
        {"ready-fd", 1, 0, 'r'},
        {0, 0, 0, 0},
    };
    int new_log_method = LOG_METHOD_SYSLOG;
    int log_method_set = 0;
    int log_level = LOG_NOTICE;
    int dofork = 1;
    int manager_mode = 0;
    int ready_fd = -1;
    /* getopt_long()'s return is int; specifying the variable to contain
     * this return value as char depends on endian-specific behavior,
     * breaking utterly on big endian (i.e., PowerPC)
     */
    int c;
    int command_fd = -1;
    const char *socket_id = NULL;

    while (1) {
        c = getopt_long(argc, argv, "dfhl:mr:s:v:",
                        long_options, &option_index);

        if (c == -1) {
            break;
        }

        switch (c) {
        case 'l':
            if (strncmp(optarg, "stdout", 6) == 0) {
                new_log_method = LOG_METHOD_STDOUT;
            } else if (strncmp(optarg, "syslog", 6) == 0) {
                new_log_method = LOG_METHOD_SYSLOG;
            } else {
                printf("Unknown log method %s\n", optarg);
                usage();
                return -1;
            }

            log_method_set = 1;
            break;

        case 'f':
            dofork = 0;
            break;

        case 'd':
            dofork = 0;
            debug_mode = 1;
            new_log_method = LOG_METHOD_STDOUT;
            log_level = LOG_DEBUG;
            break;

        case 'm':
            manager_mode = 1;
            break;

        case 's':
            socket_id = optarg;
            break;

        case 'r': {
            char *end;
            long fd = strtol(optarg, &end, 10);

            if (*optarg == '\0' || *end != '\0' || fd < 0 || fd > INT_MAX) {
                printf("Unknown ready descriptor %s\n", optarg);
                usage();
                return -1;
            }

            ready_fd = (int) fd;
            break;
        }

        case 'v': {
            int parsed_loglevel;

            if (string_to_log_level(optarg, &parsed_loglevel) != 0) {
                printf("Unknown log level %s\n", optarg);
                usage();
                return -1;
            }

            log_level = parsed_loglevel;
            break;
        }

        case 'h':
        default:
            usage();
            return -1;
        }
    }

    /* If running in foreground and log method wasn't explicitly set, use stdout */
    if (dofork == 0 && !log_method_set) {
        new_log_method = LOG_METHOD_STDOUT;
    }

    /* Apply log settings early, before any daemon code or fork */
    fuse_set_log_method(new_log_method);
    fuse_set_log_level(log_level);
    current_log_method = new_log_method;
    current_log_level = log_level;

    if (new_log_method & LOG_METHOD_SYSLOG) {
        openlog("afpfsd", LOG_PID | LOG_CONS, LOG_DAEMON);
    }

    /* If logging to stdout, enable line buffering for timely output */
    if (new_log_method & LOG_METHOD_STDOUT) {
        setvbuf(stdout, NULL, _IOLBF, 0);
    }

    if (install_fuse_wake_signal_handler() != 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Could not install FUSE wake signal handler: %s",
                       strerror(errno));
    }

    /* Now register the client callback and initialize UAMs with logging ready */
    fuse_register_afpclient();

    if (init_uams() < 0) {
        return -1;
    }

    if (socket_id != NULL) {
        snprintf(commandfilename, sizeof(commandfilename), "%s", socket_id);
    } else {
        snprintf(commandfilename, sizeof(commandfilename), "%s-%d",
                 AFPFSD_IPC_SOCKET_PATH, geteuid());
    }

    /* Mount daemons (not manager) should auto-shutdown when last volume unmounts */
    if (socket_id != NULL && !manager_mode) {
        afp_set_auto_shutdown_on_unmount(1);
    }

    if (remove_other_daemon() < 0) {
        return -1;
    }

    if ((!dofork) || go_background()) {
        if (manager_mode) {
            return run_manager_daemon();
        }

        /* Run mount daemon */
        if ((command_fd = startup_listener()) < 0) {
            goto error;
        }

        /* afpc sends its mount once its own child holds the listener. */
        if (ready_fd >= 0) {
            if (write(ready_fd, "", 1) != 1) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Could not tell afpc the daemon listens: %s",
                               strerror(errno));
            }

            close(ready_fd);
        }

        command_fd_global = command_fd;
        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "Starting up AFP FUSE controller daemon version %s", NETATALK_CLIENT_VERSION);
        afp_main_loop(command_fd);
        fuse_stop_listener();
    }

    return 0;
error:
    printf("Could not start afpfsd\n");
    return -1;
}
